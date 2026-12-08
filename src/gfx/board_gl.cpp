#include "board_gl.hpp"

#include <QElapsedTimer>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QPainter>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>

using namespace odb;

// Coverage buffer: r = 1 where the layer has copper/ink. Negative features write 0.
// Blending is ONE, ONE_MINUS_SRC_ALPHA with colour = value * coverage, alpha = coverage.
static const char *PAD_VS = R"(#version 330 core
layout(location=0) in vec2 aPos; layout(location=1) in vec4 aInst; layout(location=2) in float aMir;
uniform vec4 uView;
void main(){ float u=aPos.x*aMir, v=aPos.y;
  vec2 p = aInst.xy + vec2(u*aInst.z + v*aInst.w, -u*aInst.w + v*aInst.z);
  gl_Position = vec4((p-uView.xy)*uView.zw, 0, 1); })";
static const char *FLAT_VS = R"(#version 330 core
layout(location=0) in vec2 aPos; uniform vec4 uView;
void main(){ gl_Position = vec4((aPos-uView.xy)*uView.zw, 0, 1); })";
static const char *FLAT_FS = R"(#version 330 core
uniform float uValue; out vec4 o; void main(){ o = vec4(vec3(uValue), 1.0); })";
static const char *LINE_VS = R"(#version 330 core
layout(location=0) in vec2 aPos; layout(location=1) in vec4 aSeg; layout(location=2) in vec2 aW;
uniform vec4 uView; uniform float uPx;
out vec2 vP; flat out vec3 vI;
void main(){
  vec2 d = aSeg.zw-aSeg.xy; float len = length(d); vec2 t = len>1e-7 ? d/len : vec2(1,0); vec2 n = vec2(-t.y,t.x);
  float hw = aW.x < 0.0 ? -aW.x*uPx : max(aW.x, 0.5*uPx);
  float e = hw + uPx;
  vP = vec2(mix(-e, len+e, aPos.x*0.5+0.5), aPos.y*e);
  vI = vec3(len, hw, aW.y);
  gl_Position = vec4((aSeg.xy + t*vP.x + n*vP.y - uView.xy)*uView.zw, 0, 1); })";
static const char *LINE_FS = R"(#version 330 core
in vec2 vP; flat in vec3 vI; uniform float uPx; uniform float uValue; out vec4 o;
void main(){
  float dx = max(max(-vP.x, vP.x-vI.x), 0.0);
  float d = vI.z > 0.5 ? max(dx, abs(vP.y)) - vI.y : length(vec2(dx, vP.y)) - vI.y;
  float c = clamp(0.5 - d/uPx, 0.0, 1.0);
  if (c <= 0.0) discard;
  o = vec4(vec3(uValue*c), c); })";
static const char *COMP_VS = R"(#version 330 core
layout(location=0) in vec2 aPos; out vec2 vT;
void main(){ vT = aPos*0.5+0.5; gl_Position = vec4(aPos, 0, 1); })";
static const char *COMP_FS = R"(#version 330 core
in vec2 vT; uniform sampler2D uTex; uniform vec4 uColor; uniform float uHatch; out vec4 o;
void main(){ float c = texture(uTex, vT).r * uColor.a;
  if (uHatch > 0.5 && mod(gl_FragCoord.x+gl_FragCoord.y, 8.0) > 4.0) c *= 0.15;
  o = vec4(uColor.rgb*c, c); })";

BoardGL::BoardGL(QWidget *parent) : QOpenGLWidget(parent) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
}

BoardGL::~BoardGL() {
    if (ready_) {
        makeCurrent();
        releaseAll();
        if (quad_) glDeleteBuffers(1, &quad_);
        ms_.reset();
        resolve_.reset();
        doneCurrent();
    }
}

void BoardGL::initializeGL() {
    initializeOpenGLFunctions();
    auto str = [&](GLenum e) { return QString::fromLatin1(reinterpret_cast<const char *>(glGetString(e))); };
    glInfo_ = str(GL_RENDERER) + " | " + str(GL_VERSION);
    auto link = [&](QOpenGLShaderProgram &p, const char *vs, const char *fs) {
        if (!p.addShaderFromSourceCode(QOpenGLShader::Vertex, vs) ||
            !p.addShaderFromSourceCode(QOpenGLShader::Fragment, fs) || !p.link())
            glError_ += p.log();
    };
    link(padP_, PAD_VS, FLAT_FS);
    link(flatP_, FLAT_VS, FLAT_FS);
    link(lineP_, LINE_VS, LINE_FS);
    link(compP_, COMP_VS, COMP_FS);
    vao_.create();
    const float q[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
    quad_ = upload(q, sizeof q);
    ready_ = true;
}

GLuint BoardGL::upload(const void *data, size_t bytes) {
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBuffer(GL_ARRAY_BUFFER, b);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(bytes), data, GL_STATIC_DRAW);
    return b;
}

BoardGL::GpuLayer BoardGL::uploadLayer(const LayerGeom &g) {
    GpuLayer out;
    for (const RunGeom &r : g.runs) {
        GpuRun o;
        o.neg = r.neg;
        for (const PadGroup &p : r.pads)
            if (!p.mesh.empty() && !p.inst.empty())
                o.pads.push_back({upload(p.mesh.data(), p.mesh.size() * 4),
                                  upload(p.inst.data(), p.inst.size() * sizeof(PadInst)), int(p.mesh.size() / 2),
                                  int(p.inst.size())});
        if (!r.lines.empty()) {
            o.lines = upload(r.lines.data(), r.lines.size() * sizeof(LineInst));
            o.lineCount = int(r.lines.size());
        }
        if (!r.fans.empty()) {
            o.fans = upload(r.fans.data(), r.fans.size() * 4);
            o.fanVerts = int(r.fans.size() / 2);
            const auto &b = r.fanBox;
            const float c[] = {b[0], b[1], b[2], b[1], b[2], b[3], b[0], b[1], b[2], b[3], b[0], b[3]};
            o.cover = upload(c, sizeof c);
        }
        out.push_back(std::move(o));
    }
    return out;
}

void BoardGL::freeLayer(GpuLayer &l) {
    for (GpuRun &r : l) {
        for (GpuPads &p : r.pads) {
            glDeleteBuffers(1, &p.mesh);
            glDeleteBuffers(1, &p.inst);
        }
        for (GLuint b : {r.lines, r.fans, r.cover})
            if (b) glDeleteBuffers(1, &b);
    }
    l.clear();
}

void BoardGL::releaseAll() {
    for (GpuLayer &l : gpu_) freeLayer(l);
    gpu_.clear();
    for (GpuLayer *l : {&profile_, &hlVisible_, &hlHidden_, &hlBodies_}) freeLayer(*l);
}

void BoardGL::setJob(Job *job) {
    if (ready_) {
        makeCurrent();
        releaseAll();
        doneCurrent();
    }
    job_ = job;
    size_t n = job ? job->step.layers.size() : 0;
    gpu_.assign(n, {});
    built_.assign(n, 0);
    layers.assign(n, {});
    profileBuilt_ = false;
    hl_ = {};
    hlActive_ = hlDim_ = hlDirty_ = false;
    droppedNegatives = 0;
    update();
}

void BoardGL::buildLayerNow(int i) {
    QElapsedTimer t;
    t.start();
    Layer &l = job_->step.layers[i];
    job_->ensureFeatures(l);
    LayerGeom g = buildLayer(*job_, l.data);
    droppedNegatives += g.droppedNegatives;
    if (l.isComponent()) {
        g.runs.emplace_back();
        RunGeom &r = g.runs.back();
        for (const Component &c : job_->step.components) {
            if (c.layer != i) continue;
            for (const auto &poly : c.outlines) addPolyline(r.lines, poly, -0.7f, true);
            if (c.outlines.empty()) {
                const auto &b = c.bbox;
                addPolyline(r.lines, {b[0], b[1], b[2], b[1], b[2], b[3], b[0], b[3]}, -0.7f, true);
            }
            for (const Pin &p : c.pins) r.lines.push_back({float(p.x), float(p.y), float(p.x), float(p.y), 0.15f, 0});
        }
    }
    gpu_[i] = uploadLayer(g);
    built_[i] = 1;
    lastBuildSeconds += t.nsecsElapsed() / 1e9;
}

void BoardGL::setHighlight(const Highlight &h) {
    hl_ = h;
    hlActive_ = hlDirty_ = true;
    hlDim_ = !h.bodies.empty() || !h.discs.empty() ||
             std::any_of(h.features.begin(), h.features.end(), [](const auto &v) { return !v.empty(); });
    update();
}

void BoardGL::clearHighlight() {
    hl_ = {};
    hlActive_ = hlDim_ = false;
    hlDirty_ = true;
    update();
}

void BoardGL::buildHighlightNow() {
    for (GpuLayer *l : {&hlVisible_, &hlHidden_, &hlBodies_}) freeLayer(*l);
    LayerGeom vis, hid, body;
    hlVis_.resize(layers.size());
    for (size_t i = 0; i < layers.size(); ++i) hlVis_[i] = layers[i].visible;
    for (size_t i = 0; i < hl_.features.size(); ++i) {
        if (hl_.features[i].empty()) continue;
        LayerGeom g = buildLayer(*job_, job_->step.layers[i].data, &hl_.features[i], true);
        LayerGeom &dst = layers[i].visible ? vis : hid;
        for (RunGeom &r : g.runs) dst.runs.push_back(std::move(r));
    }
    if (!hl_.discs.empty()) {
        RunGeom a, b;
        for (const auto &d : hl_.discs) {
            int li = int(d[2]);
            bool v = li >= 0 && li < int(layers.size()) && layers[li].visible;
            (v ? a : b).lines.push_back({float(d[0]), float(d[1]), float(d[0]), float(d[1]), 0.35f, 0});
        }
        vis.runs.push_back(std::move(a));
        hid.runs.push_back(std::move(b));
    }
    RunGeom r;
    for (int ci : hl_.bodies) {
        const Component &c = job_->step.components[ci];
        for (const auto &poly : c.outlines) addPolyline(r.lines, poly, -1.4f, true);
        if (c.outlines.empty()) {
            const auto &b = c.bbox;
            addPolyline(r.lines, {b[0], b[1], b[2], b[1], b[2], b[3], b[0], b[3]}, -1.4f, true);
        }
    }
    body.runs.push_back(std::move(r));
    std::map<int, std::vector<int>> selected;
    for (auto [l, f] : hl_.selected) selected[l].push_back(f);
    for (auto &[l, list] : selected) {
        LayerGeom g = buildLayer(*job_, job_->step.layers[l].data, &list, true);
        for (RunGeom &q : g.runs) body.runs.push_back(std::move(q));
    }
    hlVisible_ = uploadLayer(vis);
    hlHidden_ = uploadLayer(hid);
    hlBodies_ = uploadLayer(body);
    hlDirty_ = false;
}

// ------------------------------------------------------------------- drawing
void BoardGL::setView(QOpenGLShaderProgram &p) {
    p.bind();
    float kx = float(2 * scale_ / width()) * (mirrored_ ? -1 : 1), ky = float(2 * scale_ / height());
    p.setUniformValue("uView", float(cx_), float(cy_), kx, ky);
    p.setUniformValue("uPx", float(1.0 / (scale_ * devicePixelRatioF())));
}

void BoardGL::drawRuns(const GpuLayer &l) {
    auto attr = [&](GLuint loc, int n, size_t stride, size_t off, int div) {
        glEnableVertexAttribArray(loc);
        glVertexAttribPointer(loc, n, GL_FLOAT, GL_FALSE, GLsizei(stride), reinterpret_cast<void *>(off));
        glVertexAttribDivisor(loc, div);
    };
    for (const GpuRun &r : l) {
        float value = r.neg ? 0.f : 1.f;
        if (r.fanVerts) {
            // Counting stencil around 128: islands are counter-clockwise (+1), holes
            // clockwise (-1), so overlapping surfaces of a run simply union.
            setView(flatP_);
            flatP_.setUniformValue("uValue", value);
            glDisableVertexAttribArray(1);
            glDisableVertexAttribArray(2);
            glEnable(GL_STENCIL_TEST);
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glStencilFunc(GL_ALWAYS, 0, 0xff);
            GLenum front = mirrored_ ? GL_BACK : GL_FRONT, back = mirrored_ ? GL_FRONT : GL_BACK;
            glStencilOpSeparate(front, GL_KEEP, GL_KEEP, GL_INCR_WRAP);
            glStencilOpSeparate(back, GL_KEEP, GL_KEEP, GL_DECR_WRAP);
            glBindBuffer(GL_ARRAY_BUFFER, r.fans);
            attr(0, 2, 8, 0, 0);
            glDrawArrays(GL_TRIANGLES, 0, r.fanVerts);
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glStencilFunc(GL_LESS, 128, 0xff);  // passes where 128 < count
            glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE);
            glBindBuffer(GL_ARRAY_BUFFER, r.cover);
            attr(0, 2, 8, 0, 0);
            glDrawArrays(GL_TRIANGLES, 0, 6);
            glDisable(GL_STENCIL_TEST);
        }
        if (!r.pads.empty()) {
            setView(padP_);
            padP_.setUniformValue("uValue", value);
            for (const GpuPads &p : r.pads) {
                glBindBuffer(GL_ARRAY_BUFFER, p.mesh);
                attr(0, 2, 8, 0, 0);
                glBindBuffer(GL_ARRAY_BUFFER, p.inst);
                attr(1, 4, sizeof(PadInst), 0, 1);
                attr(2, 1, sizeof(PadInst), offsetof(PadInst, m), 1);
                glDrawArraysInstanced(GL_TRIANGLES, 0, p.verts, p.count);
            }
        }
        if (r.lineCount) {
            setView(lineP_);
            lineP_.setUniformValue("uValue", value);
            glBindBuffer(GL_ARRAY_BUFFER, quad_);
            attr(0, 2, 8, 0, 0);
            glBindBuffer(GL_ARRAY_BUFFER, r.lines);
            attr(1, 4, sizeof(LineInst), 0, 1);
            attr(2, 2, sizeof(LineInst), offsetof(LineInst, hw), 1);
            glDrawArraysInstanced(GL_TRIANGLES, 0, 6, r.lineCount);
        }
    }
}

void BoardGL::beginLayer() {
    ms_->bind();
    glViewport(0, 0, ms_->width(), ms_->height());
    glClearColor(0, 0, 0, 0);
    glClearStencil(128);
    glStencilMask(0xff);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
}

void BoardGL::composite(const QColor &c, float opacity, bool hatch) {
    QOpenGLFramebufferObject::blitFramebuffer(resolve_.get(), ms_.get(), GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
    glViewport(0, 0, ms_->width(), ms_->height());
    compP_.bind();
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, resolve_->texture());
    compP_.setUniformValue("uTex", 0);
    compP_.setUniformValue("uColor", float(c.redF()), float(c.greenF()), float(c.blueF()), opacity);
    compP_.setUniformValue("uHatch", hatch ? 1.f : 0.f);
    glBindBuffer(GL_ARRAY_BUFFER, quad_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8, nullptr);
    glVertexAttribDivisor(0, 0);
    glDisableVertexAttribArray(1);
    glDisableVertexAttribArray(2);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

void BoardGL::paintGL() {
    glClearColor(0x0d / 255.f, 0x11 / 255.f, 0x17 / 255.f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!job_) return;
    QSize sz(std::max(1, int(std::lround(width() * devicePixelRatioF()))),
             std::max(1, int(std::lround(height() * devicePixelRatioF()))));
    if (!ms_ || ms_->size() != sz) {
        QOpenGLFramebufferObjectFormat f;
        f.setSamples(4);
        f.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
        f.setInternalTextureFormat(GL_RGBA8);
        ms_ = std::make_unique<QOpenGLFramebufferObject>(sz, f);
        resolve_ = std::make_unique<QOpenGLFramebufferObject>(sz, QOpenGLFramebufferObject::NoAttachment, GL_TEXTURE_2D, GL_RGBA8);
    }
    {
        QOpenGLVertexArrayObject::Binder vb(&vao_);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        glEnable(GL_BLEND);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

        std::vector<int> order;
        for (int i = 0; i < int(layers.size()); ++i)
            if (layers[i].visible) order.push_back(i);
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return layers[a].z < layers[b].z; });
        float dim = hlDim_ ? 0.3f : 1.f;
        for (int i : order) {
            if (!built_[i]) buildLayerNow(i);
            if (gpu_[i].empty()) continue;
            beginLayer();
            drawRuns(gpu_[i]);
            composite(layers[i].color, layers[i].opacity * dim, false);
        }
        if (!profileBuilt_) {
            LayerGeom g;
            g.runs.emplace_back();
            if (const FeatureFile *p = job_->step.profile.get())
                for (const Feature &f : p->features) {
                    if (f.kind == Kind::Surface)
                        for (const Contour &c : p->surfaces[f.aux].contours) addPolyline(g.runs[0].lines, c.pts, -0.75f, true);
                    else if (f.kind == Kind::Line)
                        addPolyline(g.runs[0].lines, {f.x, f.y, f.x2, f.y2}, -0.75f, false);
                }
            profile_ = uploadLayer(g);
            profileBuilt_ = true;
        }
        beginLayer();
        drawRuns(profile_);
        composite(QColor("#ffd33d"), 1, false);

        if (hlActive_)
            for (size_t i = 0; i < layers.size() && !hlDirty_; ++i) hlDirty_ = hlVis_.size() != layers.size() || hlVis_[i] != char(layers[i].visible);
        if (hlDirty_) buildHighlightNow();
        if (hlActive_) {
            beginLayer();
            drawRuns(hlHidden_);
            composite(QColor(0, 200, 255), 0.75f, true);
            beginLayer();
            drawRuns(hlVisible_);
            composite(QColor(0, 255, 255), 0.85f, false);
            beginLayer();
            drawRuns(hlBodies_);
            composite(QColor(255, 220, 0), 1, false);
        }
        glDisableVertexAttribArray(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glUseProgram(0);
        // hand a clean state to QPainter (it tracks the bound FBO and uses the stencil itself)
        for (GLuint a : {0u, 1u, 2u}) {
            glVertexAttribDivisor(a, 0);
            glDisableVertexAttribArray(a);
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        glClearStencil(0);
        glStencilFunc(GL_ALWAYS, 0, 0xff);
        glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
        QOpenGLFramebufferObject::bindDefault();
        if (GLenum e = glGetError()) glError_ = QString("GL error 0x%1").arg(e, 0, 16);
    }
    drawOverlay();
    ++framesDrawn;
}

void BoardGL::renderNow() {
    makeCurrent();
    paintGL();
    glFinish();
    doneCurrent();
}

void BoardGL::drawOverlay() {  // labels and crosshair in screen space (never mirrored)
    QPainter p(this);
    p.setRenderHint(QPainter::TextAntialiasing);
    QFont font = p.font();
    for (const Component &c : job_->step.components) {
        if (c.layer < 0 || !layers[c.layer].visible) continue;
        double w = (c.bbox[2] - c.bbox[0]) * scale_, h = (c.bbox[3] - c.bbox[1]) * scale_;
        if (std::max(w, h) < 24) continue;
        QPointF s = toScreen((c.bbox[0] + c.bbox[2]) / 2, (c.bbox[1] + c.bbox[3]) / 2);
        if (s.x() < -60 || s.y() < -20 || s.x() > width() + 60 || s.y() > height() + 20) continue;
        int px = int(std::clamp(std::min(w, h) * 0.45 + 4, 8.0, 16.0));
        if (font.pixelSize() != px) {
            font.setPixelSize(px);
            p.setFont(font);
        }
        p.setPen(layers[c.layer].color.lighter(115));
        p.drawText(QRectF(s.x() - 100, s.y() - px, 200, 2 * px), Qt::AlignCenter, QString::fromStdString(c.refdes));
    }
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(255, 60, 60), 2));
    font.setPixelSize(12);
    font.setBold(true);
    p.setFont(font);
    for (const auto &[pos, text] : hl_.labels) {  // route: ring on the via, text beside it
        QPointF s = toScreen(pos.x(), pos.y());
        p.setPen(QPen(QColor(255, 140, 0), 2));
        p.drawEllipse(s, 9, 9);
        QRectF box = p.fontMetrics().boundingRect(text).translated(int(s.x()) + 14, int(s.y()) - 8);
        p.fillRect(box.adjusted(-3, -1, 3, 1), QColor(20, 20, 20, 220));
        p.setPen(QColor(255, 190, 90));
        p.drawText(box, Qt::AlignCenter, text);
    }
    p.setPen(QPen(QColor(255, 60, 60), 2));
    for (const QPointF &m : hl_.markers) {
        QPointF s = toScreen(m.x(), m.y());
        p.drawEllipse(s, 22, 22);
        for (QPointF d : {QPointF(1, 0), QPointF(-1, 0), QPointF(0, 1), QPointF(0, -1)}) p.drawLine(s + d * 12, s + d * 34);
    }
}

// ---------------------------------------------------------------------- view
QPointF BoardGL::toModel(QPointF p) const {
    double sx = (p.x() - width() / 2.0) / scale_, sy = (p.y() - height() / 2.0) / scale_;
    return {cx_ + (mirrored_ ? -sx : sx), cy_ - sy};
}
QPointF BoardGL::toScreen(double x, double y) const {
    double dx = (x - cx_) * scale_;
    return {width() / 2.0 + (mirrored_ ? -dx : dx), height() / 2.0 - (y - cy_) * scale_};
}
void BoardGL::setMirrored(bool m) {
    mirrored_ = m;
    update();
}
void BoardGL::fitRect(double x0, double y0, double x1, double y1, double margin, double minSize) {
    double w = std::max({x1 - x0, minSize, 1e-3}), h = std::max({y1 - y0, minSize, 1e-3});
    cx_ = (x0 + x1) / 2;
    cy_ = (y0 + y1) / 2;
    scale_ = std::clamp(std::min(width() / w, height() / h) * (1 - 2 * margin), 1e-2, 1e5);
    update();
}
void BoardGL::zoomAt(QPointF pos, double f) {
    QPointF m = toModel(pos);
    scale_ = std::clamp(scale_ * f, 1e-2, 1e5);
    QPointF n = toModel(pos);
    cx_ += m.x() - n.x();
    cy_ += m.y() - n.y();
    update();
}

void BoardGL::wheelEvent(QWheelEvent *e) {
    zoomAt(e->position(), std::pow(1.0015, e->angleDelta().y()));
    e->accept();
}
void BoardGL::mousePressEvent(QMouseEvent *e) {
    press_ = last_ = e->position();
    down_ = true;
    panning_ = e->button() != Qt::LeftButton;
}
void BoardGL::mouseMoveEvent(QMouseEvent *e) {
    QPointF m = toModel(e->position());
    if (onMove) onMove(m.x(), m.y());
    if (!down_) return;
    if (!panning_ && (e->position() - press_).manhattanLength() > 4) panning_ = true;
    if (panning_) {
        QPointF d = (e->position() - last_) / scale_;
        cx_ -= mirrored_ ? -d.x() : d.x();
        cy_ += d.y();
        update();
    }
    last_ = e->position();
}
void BoardGL::mouseReleaseEvent(QMouseEvent *e) {
    if (down_ && !panning_ && e->button() == Qt::LeftButton && onClick) {
        QPointF m = toModel(e->position());
        onClick(m.x(), m.y());
    }
    down_ = panning_ = false;
}
void BoardGL::mouseDoubleClickEvent(QMouseEvent *e) {
    QPointF m = toModel(e->position());
    if (e->button() == Qt::LeftButton && onDoubleClick) onDoubleClick(m.x(), m.y());
}
