// OpenGL board view. Geometry is uploaded once per layer; zoom, pan and flip
// only change the view uniform.
#pragma once

#include <QColor>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFramebufferObject>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QOpenGLWidget>
#include <functional>
#include <memory>

#include "tessellate.hpp"

struct LayerState {
    bool visible = false;
    QColor color;
    float opacity = 1;
    double z = 0;
};

struct Highlight {
    std::vector<std::vector<int>> features;  // per layer: feature indices
    std::vector<int> bodies;                 // component indices (outline)
    std::vector<std::array<double, 3>> discs;  // x, y, component layer (pins without pad link)
    std::vector<QPointF> markers;            // crosshair positions, mm
    std::vector<std::pair<int, int>> selected;         // (layer, feature), drawn in yellow
    std::vector<std::pair<QPointF, QString>> labels;   // numbered layer changes of a route
};

class BoardGL : public QOpenGLWidget, protected QOpenGLExtraFunctions {
public:
    explicit BoardGL(QWidget *parent = nullptr);
    ~BoardGL() override;

    void setJob(odb::Job *job);
    std::vector<LayerState> layers;

    void setHighlight(const Highlight &h);
    void clearHighlight();
    bool highlighted() const { return hlActive_; }

    void setMirrored(bool m);
    bool mirrored() const { return mirrored_; }
    void fitRect(double x0, double y0, double x1, double y1, double margin, double minSize = 0);
    void zoomAt(QPointF pos, double factor);
    void zoomCenter(double factor) { zoomAt(QPointF(width() / 2.0, height() / 2.0), factor); }
    double pxPerMm() const { return scale_; }
    QPointF toModel(QPointF p) const;
    QPointF toScreen(double x, double y) const;

    std::function<void(double, double)> onMove, onClick, onDoubleClick;
    QString glInfo() const { return glInfo_; }
    QString glError() const { return glError_; }
    double lastBuildSeconds = 0;
    long droppedNegatives = 0;
    void renderNow();      // draw one frame and wait for the GPU (benchmark)
    long framesDrawn = 0;  // proves that benchmark frames were really rendered

protected:
    void initializeGL() override;
    void paintGL() override;
    void wheelEvent(QWheelEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;

private:
    struct GpuPads {
        GLuint mesh, inst;
        int verts, count;
    };
    struct GpuRun {
        bool neg = false;
        std::vector<GpuPads> pads;
        GLuint lines = 0, fans = 0, cover = 0;
        int lineCount = 0, fanVerts = 0;
    };
    using GpuLayer = std::vector<GpuRun>;

    GLuint upload(const void *data, size_t bytes);
    GpuLayer uploadLayer(const odb::LayerGeom &g);
    void freeLayer(GpuLayer &l);
    void releaseAll();
    void buildLayerNow(int i);
    void buildHighlightNow();
    void drawRuns(const GpuLayer &l);
    void beginLayer();
    void composite(const QColor &c, float opacity, bool hatch);
    void setView(QOpenGLShaderProgram &p);
    void drawOverlay();

    odb::Job *job_ = nullptr;
    std::vector<GpuLayer> gpu_;
    std::vector<char> built_;
    GpuLayer profile_;
    GpuLayer hlVisible_, hlHidden_, hlBodies_;
    Highlight hl_;
    bool hlActive_ = false, hlDim_ = false, hlDirty_ = false, profileBuilt_ = false;
    std::vector<char> hlVis_;  // layer visibility the highlight was built for

    QOpenGLShaderProgram padP_, lineP_, flatP_, compP_;
    QOpenGLVertexArrayObject vao_;
    GLuint quad_ = 0;
    std::unique_ptr<QOpenGLFramebufferObject> ms_, resolve_;
    QString glInfo_, glError_;

    double cx_ = 0, cy_ = 0, scale_ = 5;  // centre (mm), logical px per mm
    bool mirrored_ = false;
    QPointF press_, last_;
    bool down_ = false, panning_ = false, ready_ = false;
};
