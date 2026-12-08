#pragma once

#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QTimer>
#include <QTreeWidget>
#include <memory>
#include <set>

#include "core/connect.hpp"
#include "core/search.hpp"
#include "gfx/board_gl.hpp"

class MainWindow : public QMainWindow {
public:
    MainWindow();
    ~MainWindow() override;

    bool openPath(const QString &path, const QString &step = {}, bool quiet = false);
    void setSide(const std::string &side, const std::set<std::string> *types = nullptr);
    void flip() { setSide(side_ == "top" ? "bottom" : "top"); }
    void fit();
    bool searchAndGo(const QString &query);  // activate the first hit
    void clearHighlight();
    void applyPreset(const std::string &name);
    enum class Tool { Select, Path };
    void setTool(Tool t);        // Select: copper on one layer; Path: routes through vias
    void setLargeNets(bool on);  // may a click show all of GND and the like?
    void queryAt(double x, double y);   // click
    void selectAt(double x, double y);  // double-click: component, or the whole net (Path tool)
    void followPin(int row);            // show the route to a pin of the connections list
    void followNext(int delta);
    int connectionCount() const { return int(trace_.pins.size()); }

    BoardGL *view() { return view_; }
    odb::Job *job() { return job_.get(); }
    const std::string &side() const { return side_; }
    QString message() const;

protected:
    void dragEnterEvent(QDragEnterEvent *) override;
    void dropEvent(QDropEvent *) override;
    bool eventFilter(QObject *, QEvent *) override;

private:
    struct HitResult {
        int comp = -1, layer = -1, feature = -1;
    };
    void buildActions();
    void setLayerVisible(int i, bool on);
    void sidePreset(const std::string &side, const std::set<std::string> &types);
    void updateZ();
    void updateSideLabel();
    void refreshSearch();
    void activateItem(QTreeWidgetItem *);
    void showComponent(int ci);
    void showNet(int ni, bool zoom = true);
    void showConnected();
    enum class Scope { One, Layer, All };       // how far the copper is followed
    void setSelection(int layer, int feature, Scope scope = Scope::All);  // -1: none
    void pickFeature(int layer, int feature);   // select with the current tool
    QString featureText(int layer, int feature) const;
    QString routeText(const odb::Route &r) const;
    HitResult hitTest(double x, double y);
    QString fmt(double v) const;

    std::unique_ptr<odb::Job> job_;
    std::unique_ptr<odb::SearchIndex> index_;
    std::unique_ptr<odb::Connectivity> con_;
    odb::Trace trace_;
    int selLayer_ = -1, selFeature_ = -1;
    Scope selScope_ = Scope::All;
    Tool tool_ = Tool::Select;
    bool largeNets_ = false;
    QAction *selectAct_ = nullptr, *pathAct_ = nullptr, *largeAct_ = nullptr;
    std::vector<odb::Hit> hits_;
    std::array<double, 4> board_{};
    std::string side_ = "top";
    QString path_;
    bool inch_ = false, updating_ = false;

    BoardGL *view_;
    QLineEdit *edit_;
    QTreeWidget *results_, *tree_, *pins_;
    QLabel *netLabel_, *selInfo_, *info_, *coord_, *sideLabel_;
    QComboBox *steps_;
    QAction *stepAction_ = nullptr;
    QTimer debounce_;
};
