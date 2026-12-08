// odbview [board] [--step S]
// Developer modes:
//   odbview --bench <board>           frame timings only (no names, no images)
//   odbview --shots <board> <outdir>  scripted run that saves images: SYNTHETIC BOARDS ONLY

#include <QApplication>
#include <QElapsedTimer>
#include <QSurfaceFormat>
#include <QTimer>
#include <cstdio>

#include "main_window.hpp"

static double frame(MainWindow &w) {
    QElapsedTimer t;
    t.start();
    w.view()->renderNow();
    return t.nsecsElapsed() / 1e6;
}

static int bench(MainWindow &w, const QString &path) {
    QElapsedTimer t;
    t.start();
    if (!w.openPath(path, {}, true)) return 1;
    std::printf("load %.2f s\n", t.nsecsElapsed() / 1e9);
    frame(w);
    std::printf("renderer: %s\nfirst top-side build + upload %.2f s\n", qPrintable(w.view()->glInfo()),
                w.view()->lastBuildSeconds);
    auto sweep = [&](const char *name) {
        w.fit();
        frame(w);
        for (double z : {1.0, 5.0, 30.0}) {
            w.fit();
            w.view()->zoomCenter(z);
            frame(w);
            double sum = 0, worst = 0;
            for (int i = 0; i < 20; ++i) {
                w.view()->zoomCenter(i % 2 ? 1.02 : 1 / 1.02);
                double ms = frame(w);
                sum += ms;
                worst = std::max(worst, ms);
            }
            std::printf("%-22s zoom %2.0fx: avg %.1f ms, worst %.1f ms per frame\n", name, z, sum / 20, worst);
        }
    };
    sweep("top side");
    w.view()->lastBuildSeconds = 0;
    t.restart();
    w.flip();
    frame(w);
    std::printf("first flip to bottom %.0f ms\n", t.nsecsElapsed() / 1e6);
    t.restart();
    w.flip();
    frame(w);
    std::printf("flip back %.0f ms\n", t.nsecsElapsed() / 1e6);
    w.applyPreset("all");
    t.restart();
    frame(w);
    std::printf("build all board layers %.2f s\n", t.nsecsElapsed() / 1e9);
    sweep("all board layers");
    std::printf("frames really drawn: %ld\n", w.view()->framesDrawn);
    std::printf("negative features inside user symbols (not drawn): %ld\nGL errors: %s\n", w.view()->droppedNegatives,
                w.view()->glError().isEmpty() ? "none" : qPrintable(w.view()->glError()));
    return 0;
}

static int shots(MainWindow &w, const QString &path, const QString &dir) {
    if (!w.openPath(path, {}, true)) return 1;
    auto save = [&](const char *n) {
        frame(w);
        QApplication::processEvents();
        // not w.grab(): that redirects the overlay QPainter and loses labels/crosshair
        w.view()->grabFramebuffer().save(dir + "/" + n + ".png");
        std::printf("%-8s side=%s mirrored=%d | %s\n", n, w.side().c_str(), int(w.view()->mirrored()),
                    qPrintable(w.message()));
    };
    save("1_top");
    w.searchAndGo("U2");
    save("2_u2");
    w.searchAndGo("n:DATA_R");
    save("3_net");
    w.clearHighlight();
    w.setSide("top");
    w.fit();
    w.queryAt(32.0, 10.0);
    w.view()->zoomAt(w.view()->toScreen(16, 26), 3);
    save("4_zoom");
    w.applyPreset("all");
    w.fit();
    save("5_all");
    w.clearHighlight();
    w.applyPreset("top");
    w.fit();
    w.queryAt(22, 16);  // DATA trace
    save("6_trace");
    w.queryAt(29, 16.1);  // DATA_R, top layer only
    save("6b_layer");
    w.queryAt(10.8, 30);  // GND pad, large nets off
    save("6c_gnd");
    w.setTool(MainWindow::Tool::Path);
    w.selectAt(10.8, 30);  // still only the pad
    save("6d_gnd_path");
    w.setLargeNets(true);
    w.selectAt(10.8, 30);  // all of GND, same view
    save("6e_gnd_all");
    w.setLargeNets(false);
    w.selectAt(29, 16.1);  // DATA_R: via, inner layer, via, bottom
    save("7_net");
    w.followNext(-1);
    save("8_route");
    w.grab().save(dir + "/9_window.png");  // docks
    std::printf("GL: %s errors: %s\n", qPrintable(w.view()->glInfo()),
                w.view()->glError().isEmpty() ? "none" : qPrintable(w.view()->glError()));
    return 0;
}

int main(int argc, char **argv) {
    QSurfaceFormat f;
    f.setVersion(3, 3);
    f.setProfile(QSurfaceFormat::CoreProfile);
    QStringList raw;
    for (int i = 1; i < argc; ++i) raw << QString::fromLocal8Bit(argv[i]);
    if (raw.contains("--bench")) f.setSwapInterval(0);
    QSurfaceFormat::setDefaultFormat(f);
    QApplication app(argc, argv);
    app.setStyle("Fusion");
    QStringList a = app.arguments().mid(1);
    QString mode, step;
    if (!a.isEmpty() && (a[0] == "--bench" || a[0] == "--shots")) mode = a.takeFirst();
    if (int i = int(a.indexOf("--step")); i >= 0 && i + 1 < a.size()) {
        step = a[i + 1];
        a.remove(i, 2);
    }
    MainWindow w;
    w.resize(1500, 950);
    w.show();
    if (!mode.isEmpty()) {
        int rc = 2;
        QTimer::singleShot(300, &w, [&] {
            if (mode == "--bench" && a.size() >= 1) rc = bench(w, a[0]);
            if (mode == "--shots" && a.size() >= 2) rc = shots(w, a[0], a[1]);
            std::fflush(stdout);
            app.quit();
        });
        app.exec();
        return rc;
    }
    if (!a.isEmpty()) QTimer::singleShot(0, &w, [&] { w.openPath(a[0], step); });
    return app.exec();
}
