#include "main_window.hpp"

#include <QAction>
#include <QApplication>
#include <QColorDialog>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSettings>
#include <QStatusBar>
#include <QToolBar>
#include <QVBoxLayout>
#include <algorithm>

#include "core/loader.hpp"
#include "core/util.hpp"

using namespace odb;

static QString qs(const std::string &s) { return QString::fromStdString(s); }

static std::string typeKey(const Layer &l) { return l.isCopper() ? "copper" : l.isDrill() ? "drill" : l.type; }
static const std::set<std::string> DEFAULT_TYPES = {"copper", "SILK_SCREEN", "COMPONENT"};

static float opacityOf(const Layer &l) {
    std::string t = typeKey(l);
    if (t == "copper") return 0.85f;
    if (t == "SOLDER_MASK") return 0.35f;
    if (t == "SOLDER_PASTE") return 0.5f;
    if (t == "SILK_SCREEN") return 0.95f;
    if (t == "COMPONENT" || t == "drill") return 1.f;
    return 0.7f;
}

static QColor defaultColor(const Layer &l, int &inner) {
    static const char *INNER[] = {"#c75450", "#4fa86b", "#a272c9", "#3fb3b3", "#c98a3f", "#7f8fc9"};
    std::string t = typeKey(l);
    bool b = l.side == "bottom";
    if (t == "copper") return l.side == "top" ? "#d9a441" : b ? "#4f9be0" : INNER[inner++ % 6];
    if (t == "SILK_SCREEN") return b ? "#d8e6ff" : "#f0f0f0";
    if (t == "SOLDER_MASK") return b ? "#2e7ea0" : "#2ea043";
    if (t == "SOLDER_PASTE") return "#9da5b0";
    if (t == "COMPONENT") return b ? "#a8c8ff" : "#e6e6e6";
    if (t == "drill") return "#05070a";
    return "#8b949e";
}

static QIcon swatch(const QColor &c) {
    QPixmap pm(14, 14);
    pm.fill(c);
    return pm;
}

MainWindow::MainWindow() {
    setWindowTitle("ODB-view (C++)");
    setAcceptDrops(true);
    view_ = new BoardGL;
    setCentralWidget(view_);
    inch_ = QSettings("odbview", "odbview-cpp").value("inch", false).toBool();

    // search dock
    auto *sw = new QWidget;
    auto *sl = new QVBoxLayout(sw);
    edit_ = new QLineEdit;
    edit_->setPlaceholderText("Refdes or net  (U12, R1*, n:GND, p:10K)");
    edit_->setClearButtonEnabled(true);
    edit_->installEventFilter(this);
    info_ = new QLabel("Open a board to search");
    results_ = new QTreeWidget;
    results_->setHeaderLabels({"Name", "Side", "Info"});
    results_->setRootIsDecorated(false);
    results_->setUniformRowHeights(true);
    results_->setColumnWidth(0, 130);
    results_->setColumnWidth(1, 45);
    sl->addWidget(edit_);
    sl->addWidget(info_);
    sl->addWidget(results_);
    auto *d1 = new QDockWidget("Search");
    d1->setWidget(sw);
    addDockWidget(Qt::LeftDockWidgetArea, d1);
    debounce_.setSingleShot(true);
    debounce_.setInterval(120);
    connect(&debounce_, &QTimer::timeout, this, [this] { refreshSearch(); });
    connect(edit_, &QLineEdit::textChanged, this, [this] { debounce_.start(); });
    connect(edit_, &QLineEdit::returnPressed, this, [this] {
        if (debounce_.isActive()) {
            debounce_.stop();
            refreshSearch();
        }
        activateItem(results_->currentItem());
    });
    connect(results_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *i) { activateItem(i); });
    connect(results_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *i) { activateItem(i); });

    // layer dock
    auto *lw = new QWidget;
    auto *ll = new QVBoxLayout(lw);
    auto *row = new QHBoxLayout;
    for (const char *n : {"Top", "Bottom", "All", "None"}) {
        auto *b = new QPushButton(n);
        connect(b, &QPushButton::clicked, this, [this, k = odb::lower(n)] { applyPreset(k); });
        row->addWidget(b);
    }
    ll->addLayout(row);
    tree_ = new QTreeWidget;
    tree_->setHeaderLabels({"Layer", "Side", "Type"});
    tree_->setRootIsDecorated(false);
    tree_->setColumnWidth(0, 160);
    tree_->setColumnWidth(1, 45);
    ll->addWidget(tree_);
    auto *d2 = new QDockWidget("Layers");
    d2->setWidget(lw);
    addDockWidget(Qt::RightDockWidgetArea, d2);
    connect(tree_, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem *it, int col) {
        if (!updating_ && col == 0) setLayerVisible(tree_->indexOfTopLevelItem(it), it->checkState(0) == Qt::Checked);
    });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *it, int) {
        int i = tree_->indexOfTopLevelItem(it);
        QColor c = QColorDialog::getColor(view_->layers[i].color, this, "Layer colour");
        if (!c.isValid()) return;
        view_->layers[i].color = c;
        updating_ = true;
        it->setIcon(0, swatch(c));
        updating_ = false;
        view_->update();
    });

    coord_ = new QLabel;
    coord_->setMinimumWidth(230);
    sideLabel_ = new QLabel;
    statusBar()->addPermanentWidget(coord_);
    statusBar()->addPermanentWidget(sideLabel_);
    updateSideLabel();
    buildActions();
    view_->onMove = [this](double x, double y) {
        coord_->setText(QString("X %1  Y %2%3").arg(fmt(x), fmt(y), inch_ ? "" : " mm"));
    };
    view_->onClick = [this](double x, double y) { queryAt(x, y); };
    view_->onDoubleClick = [this](double x, double y) { selectAt(x, y); };
    statusBar()->showMessage("Open an ODB++ board (Ctrl+O), or drop a .tgz/.zip/folder here");
}

MainWindow::~MainWindow() { view_->setJob(nullptr); }

void MainWindow::buildActions() {
    auto *tb = addToolBar("Main");
    tb->setMovable(false);
    auto act = [&](const QString &text, const QString &key, auto fn, bool onBar = true) {
        auto *a = new QAction(text, this);
        if (!key.isEmpty()) a->setShortcut(QKeySequence(key));
        a->setToolTip(key.isEmpty() ? text : text + " (" + key + ")");
        connect(a, &QAction::triggered, this, fn);
        addAction(a);
        if (onBar) tb->addAction(a);
    };
    auto lastDir = [] { return QSettings("odbview", "odbview-cpp").value("last_dir").toString(); };
    act("Open…", "Ctrl+O", [=, this] {
        QString p = QFileDialog::getOpenFileName(this, "Open ODB++ archive", lastDir(),
                                                 "ODB++ archives (*.tgz *.tar *.gz *.zip);;All files (*)");
        if (!p.isEmpty()) openPath(p);
    });
    act("Open folder…", "Ctrl+Shift+O", [=, this] {
        QString p = QFileDialog::getExistingDirectory(this, "Open ODB++ job folder", lastDir());
        if (!p.isEmpty()) openPath(p);
    });
    tb->addSeparator();
    act("Fit", "Home", [this] { fit(); });
    act("Flip board", "F", [this] { flip(); });
    act("Top", "T", [this] { setSide("top"); });
    act("Bottom", "B", [this] { setSide("bottom"); });
    tb->addSeparator();
    act("Clear", "Esc", [this] { clearHighlight(); });
    act("mm/inch", "U", [this] {
        inch_ = !inch_;
        QSettings("odbview", "odbview-cpp").setValue("inch", inch_);
        coord_->setText(inch_ ? "units: inch" : "units: mm");
    });
    act("Find", "Ctrl+F", [this] {
        edit_->setFocus();
        edit_->selectAll();
    }, false);
    act("Zoom in", "+", [this] { view_->zoomCenter(1.4); }, false);
    act("Zoom in", "=", [this] { view_->zoomCenter(1.4); }, false);
    act("Zoom out", "-", [this] { view_->zoomCenter(1 / 1.4); }, false);
    steps_ = new QComboBox;
    stepAction_ = tb->addWidget(steps_);
    stepAction_->setVisible(false);
    connect(steps_, &QComboBox::activated, this, [this](int i) {
        if (job_ && steps_->itemText(i) != qs(job_->step.name)) openPath(path_, steps_->itemText(i));
    });
}

QString MainWindow::message() const { return statusBar()->currentMessage(); }
QString MainWindow::fmt(double v) const {
    return inch_ ? QString::number(v / 25.4, 'f', 4) + "\"" : QString::number(v, 'f', 3);
}

// ------------------------------------------------------------------------ open
bool MainWindow::openPath(const QString &path, const QString &step, bool quiet) {
    statusBar()->showMessage("Loading…");
    QApplication::setOverrideCursor(Qt::WaitCursor);
    std::unique_ptr<Job> job;
    QString err;
    try {
        job = loadJob(std::filesystem::path(path.toStdWString()), step.toStdString());
    } catch (const std::exception &e) {
        err = e.what();
    }
    QApplication::restoreOverrideCursor();
    if (!job) {
        statusBar()->showMessage("Load failed");
        if (!quiet) QMessageBox::critical(this, "Could not open board", err);
        return false;
    }
    path_ = path;
    QSettings("odbview", "odbview-cpp").setValue("last_dir", QFileInfo(path).absolutePath());
    index_.reset();
    hits_.clear();
    view_->setJob(job.get());  // before the old job is destroyed
    job_ = std::move(job);
    const Step &s = job_->step;
    setWindowTitle(QString("ODB-view (C++) - %1 / %2").arg(qs(job_->name), qs(s.name)));

    updating_ = true;
    tree_->clear();
    int inner = 0;
    for (size_t i = 0; i < s.layers.size(); ++i) {
        const Layer &l = s.layers[i];
        view_->layers[i].color = defaultColor(l, inner);
        view_->layers[i].opacity = opacityOf(l);
        QString tag = l.side == "top" ? "T" : l.side == "bottom" ? "B" : l.side == "inner" ? "I" : l.side == "both" ? "T+B" : "-";
        auto *it = new QTreeWidgetItem({qs(l.name), tag, qs(odb::lower(l.type)).replace('_', ' ')});
        it->setFlags(it->flags() | Qt::ItemIsUserCheckable);
        it->setCheckState(0, Qt::Unchecked);
        it->setIcon(0, swatch(view_->layers[i].color));
        it->setToolTip(0, "Double-click to change colour");
        tree_->addTopLevelItem(it);
    }
    updating_ = false;
    steps_->clear();
    for (auto &n : job_->stepNames) steps_->addItem(qs(n));
    steps_->setCurrentText(qs(s.name));
    stepAction_->setVisible(job_->stepNames.size() > 1);

    index_ = std::make_unique<SearchIndex>(s);
    refreshSearch();
    board_ = s.bbox();
    setSide("top", &DEFAULT_TYPES);
    fit();
    statusBar()->showMessage(QString("%1 components, %2 nets, loaded in %3 s")
                                 .arg(s.components.size())
                                 .arg(s.nets.size())
                                 .arg(job_->timings.back().second, 0, 'f', 2), 8000);
    return true;
}

void MainWindow::dragEnterEvent(QDragEnterEvent *e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}
void MainWindow::dropEvent(QDropEvent *e) {
    if (!e->mimeData()->urls().isEmpty()) openPath(e->mimeData()->urls().first().toLocalFile());
}

// ---------------------------------------------------------------- layers, side
void MainWindow::setLayerVisible(int i, bool on) {
    view_->layers[i].visible = on;
    updating_ = true;
    tree_->topLevelItem(i)->setCheckState(0, on ? Qt::Checked : Qt::Unchecked);
    updating_ = false;
    view_->update();
}

void MainWindow::sidePreset(const std::string &side, const std::set<std::string> &types) {
    const auto &ls = job_->step.layers;
    for (int i = 0; i < int(ls.size()); ++i) {
        if (ls[i].side == "top" || ls[i].side == "bottom")
            setLayerVisible(i, ls[i].side == side && types.count(typeKey(ls[i])));
        else if (ls[i].side == "both" && !types.count("drill"))
            setLayerVisible(i, false);
    }
}

void MainWindow::setSide(const std::string &side, const std::set<std::string> *types) {
    if (!job_) return;
    std::set<std::string> t;
    if (types) {
        t = *types;
    } else {  // keep the kinds of layers shown on the current side
        for (size_t i = 0; i < job_->step.layers.size(); ++i) {
            const Layer &l = job_->step.layers[i];
            if (view_->layers[i].visible && (l.side == side_ || l.side == "both")) t.insert(typeKey(l));
        }
        if (t.empty() || (t.size() == 1 && t.count("drill"))) t.insert(DEFAULT_TYPES.begin(), DEFAULT_TYPES.end());
    }
    side_ = side;
    sidePreset(side, t);
    updateZ();
    view_->setMirrored(side == "bottom");
    updateSideLabel();
}

void MainWindow::applyPreset(const std::string &name) {
    if (!job_) return;
    const auto &ls = job_->step.layers;
    if (name == "top" || name == "bottom") {
        for (int i = 0; i < int(ls.size()); ++i)
            if (ls[i].side != "top" && ls[i].side != "bottom") setLayerVisible(i, false);
        setSide(name, &DEFAULT_TYPES);
    } else {
        for (int i = 0; i < int(ls.size()); ++i) setLayerVisible(i, name == "all" && ls[i].context == "BOARD");
    }
}

void MainWindow::updateZ() {
    const auto &ls = job_->step.layers;
    int n = int(ls.size());
    for (int i = 0; i < n; ++i) {
        double z = side_ == "top" ? n - i : i;
        if (ls[i].isDrill()) z = 3 * n;
        else if (ls[i].isComponent()) z += 2 * n;
        view_->layers[i].z = z;
    }
}

void MainWindow::updateSideLabel() {
    bool top = side_ == "top";
    sideLabel_->setText(top ? "  VIEW: TOP  " : "  VIEW: BOTTOM (mirrored)  ");
    sideLabel_->setStyleSheet(top ? "background:#5a4a1a;color:#ffe9a8;font-weight:bold;padding:2px"
                                  : "background:#1a3a5a;color:#bfe0ff;font-weight:bold;padding:2px");
}

void MainWindow::fit() {
    if (job_) view_->fitRect(board_[0], board_[1], board_[2], board_[3], 0.04);
}

// ---------------------------------------------------------------------- search
void MainWindow::refreshSearch() {
    results_->clear();
    hits_.clear();
    if (!index_) return;
    QString q = edit_->text().trimmed();
    if (q.isEmpty()) {
        info_->setText(QString("%1 components, %2 nets").arg(index_->compCount()).arg(index_->netCount()));
        return;
    }
    hits_ = index_->search(q.toStdString());
    for (const Hit &h : hits_) {
        auto *it = new QTreeWidgetItem({qs(h.name), h.type == Hit::Comp ? qs(h.side) : "net", qs(h.detail)});
        if (h.type == Hit::Comp) it->setForeground(1, QColor(h.side == "TOP" ? "#c08a1a" : "#2f81f7"));
        results_->addTopLevelItem(it);
    }
    if (!hits_.empty()) results_->setCurrentItem(results_->topLevelItem(0));
    info_->setText(hits_.empty() ? "no matches"
                                 : QString("%1%2 matches - Enter to go").arg(hits_.size()).arg(hits_.size() >= 500 ? "+" : ""));
}

void MainWindow::activateItem(QTreeWidgetItem *it) {
    int i = it ? results_->indexOfTopLevelItem(it) : -1;
    if (i < 0 || i >= int(hits_.size())) return;
    if (hits_[i].type == Hit::Comp) showComponent(hits_[i].index);
    else showNet(hits_[i].index);
}

bool MainWindow::searchAndGo(const QString &q) {
    edit_->setText(q);
    debounce_.stop();
    refreshSearch();
    activateItem(results_->currentItem());
    return !hits_.empty();
}

bool MainWindow::eventFilter(QObject *o, QEvent *e) {
    if (o == edit_ && e->type() == QEvent::KeyPress) {
        int k = static_cast<QKeyEvent *>(e)->key(), n = results_->topLevelItemCount();
        if ((k == Qt::Key_Down || k == Qt::Key_Up) && n) {
            int c = results_->indexOfTopLevelItem(results_->currentItem()) + (k == Qt::Key_Down ? 1 : -1);
            results_->setCurrentItem(results_->topLevelItem(std::clamp(c, 0, n - 1)));
            return true;
        }
    }
    return QMainWindow::eventFilter(o, e);
}

// ------------------------------------------------------------------- highlight
void MainWindow::clearHighlight() {
    view_->clearHighlight();
    statusBar()->clearMessage();
}

void MainWindow::showComponent(int ci) {
    const Component &c = job_->step.components[ci];
    if (c.side != side_) setSide(c.side);
    Highlight h;
    h.features.resize(job_->step.layers.size());
    h.bodies = {ci};
    for (const Pin &p : c.pins) {
        for (auto [l, f] : p.fids) h.features[l].push_back(f);
        if (p.fids.empty()) h.discs.push_back({p.x, p.y, double(c.layer)});
    }
    h.markers = {QPointF((c.bbox[0] + c.bbox[2]) / 2, (c.bbox[1] + c.bbox[3]) / 2)};
    view_->setHighlight(h);
    view_->fitRect(c.bbox[0], c.bbox[1], c.bbox[2], c.bbox[3], 0.3, 4);
    statusBar()->showMessage(QString("%1 (%2)  part %3  at X %4 Y %5  rot %6°  %7 pins")
                                 .arg(qs(c.refdes), c.sideTag(), c.part.empty() ? "-" : qs(c.part), fmt(c.x), fmt(c.y))
                                 .arg(c.rot)
                                 .arg(c.pins.size()));
}

void MainWindow::showNet(int ni) {
    const Net &n = job_->step.nets[ni];
    Highlight h;
    h.features.resize(job_->step.layers.size());
    std::array<double, 4> r = {1e300, 1e300, -1e300, -1e300}, b;
    auto add = [&](const std::array<double, 4> &q) {
        r = {std::min(r[0], q[0]), std::min(r[1], q[1]), std::max(r[2], q[2]), std::max(r[3], q[3])};
    };
    for (const SubNet &s : n.subnets)
        for (auto [l, f] : s.fids) {
            h.features[l].push_back(f);
            const FeatureFile &ff = job_->step.layers[l].data;
            if (featureBBox(ff, ff.features[f], b)) add(b);
        }
    QStringList refs;
    bool top = false, bot = false;
    for (auto [ci, pi] : n.pins) {
        const Component &c = job_->step.components[ci];
        const Pin &p = c.pins[pi];
        (c.side == "top" ? top : bot) = true;
        if (p.fids.empty()) h.discs.push_back({p.x, p.y, double(c.layer)});
        add({p.x, p.y, p.x, p.y});
        if (refs.size() < 12) refs << qs(c.refdes + "." + p.name);
    }
    if (r[0] <= r[2]) {
        if (std::max(r[2] - r[0], r[3] - r[1]) < 3) h.markers = {QPointF((r[0] + r[2]) / 2, (r[1] + r[3]) / 2)};
        view_->fitRect(r[0], r[1], r[2], r[3], 0.12, 4);
    }
    view_->setHighlight(h);
    statusBar()->showMessage(QString("Net %1: %2 pins (%3)  %4%5")
                                 .arg(qs(n.name))
                                 .arg(n.pins.size())
                                 .arg(top && bot ? "TOP/BOT" : top ? "TOP" : bot ? "BOT" : "-", refs.join(", "),
                                      n.pins.size() > 12 ? "…" : ""));
}

// ----------------------------------------------------------------------- query
MainWindow::HitResult MainWindow::hitTest(double x, double y) {
    HitResult r;
    if (!job_) return r;
    const Step &s = job_->step;
    double tol = 3.0 / view_->pxPerMm();
    std::vector<int> order;
    for (int i = 0; i < int(s.layers.size()); ++i)
        if (view_->layers[i].visible && !s.layers[i].isComponent()) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return view_->layers[a].z > view_->layers[b].z; });
    for (int li : order) {
        const FeatureFile &ff = s.layers[li].data;
        for (int f = int(ff.features.size()) - 1; f >= 0; --f)
            if (!ff.features[f].neg && featureHit(*job_, ff, ff.features[f], x, y, tol)) {
                r.layer = li;
                r.feature = f;
                return r;
            }
    }
    double best = 1e300;
    for (int i = 0; i < int(s.components.size()); ++i) {
        const Component &c = s.components[i];
        if (c.layer < 0 || !view_->layers[c.layer].visible) continue;
        if (x < c.bbox[0] - tol || x > c.bbox[2] + tol || y < c.bbox[1] - tol || y > c.bbox[3] + tol) continue;
        double a = (c.bbox[2] - c.bbox[0]) * (c.bbox[3] - c.bbox[1]);
        if (a < best) {
            best = a;
            r.comp = i;
        }
    }
    return r;
}

void MainWindow::queryAt(double x, double y) {
    HitResult h = hitTest(x, y);
    if (h.comp >= 0) {
        const Component &c = job_->step.components[h.comp];
        statusBar()->showMessage(QString("Component %1 (%2) part %3 - double-click to highlight")
                                     .arg(qs(c.refdes), c.sideTag(), c.part.empty() ? "-" : qs(c.part)));
        return;
    }
    if (h.layer < 0) {
        statusBar()->showMessage(QString("X %1  Y %2: nothing here").arg(fmt(x), fmt(y)));
        return;
    }
    const Layer &l = job_->step.layers[h.layer];
    const Feature &f = l.data.features[h.feature];
    static const char *kinds[] = {"pad", "line", "arc", "surface", "text", "?"};
    QStringList parts = {"Layer " + qs(l.name), kinds[int(f.kind)]};
    if (f.sym >= 0 && f.sym < int(l.data.symbols.size())) parts.last() += " " + qs(l.data.symbols[f.sym].name);
    int ni = h.feature < int(l.featureNet.size()) ? l.featureNet[h.feature] : -1;
    if (ni >= 0) parts << "net " + qs(job_->step.nets[ni].name);
    auto pp = job_->step.padPin.find(fidKey(h.layer, h.feature));
    if (pp != job_->step.padPin.end()) {
        const Component &c = job_->step.components[pp->second.first];
        for (const Pin &p : c.pins)
            if (p.index == pp->second.second) parts << qs(c.refdes + "." + p.name);
    }
    statusBar()->showMessage(parts.join("  ·  ") + (ni >= 0 ? "  - double-click to highlight net" : ""));
}

void MainWindow::selectAt(double x, double y) {
    HitResult h = hitTest(x, y);
    if (h.comp >= 0) return showComponent(h.comp);
    if (h.layer < 0) return;
    const Layer &l = job_->step.layers[h.layer];
    int ni = h.feature < int(l.featureNet.size()) ? l.featureNet[h.feature] : -1;
    if (ni >= 0 && upper(job_->step.nets[ni].name) != "$NONE$") return showNet(ni);
    auto pp = job_->step.padPin.find(fidKey(h.layer, h.feature));
    if (pp != job_->step.padPin.end()) showComponent(pp->second.first);
}
