// PointCloudClassification: classify an aerial LiDAR point cloud with a GeoKernel AI model and
// compare the result with the provider's own classification in the 3D point preview.
#include "SampleSupport.h"

#include <AiPointCloud.h>
#include <GeoKernel.Viewer3D/LasPointCloud.h>
#include <GeoKernel.Viewer3D/ViewerController.h>

#include <QApplication>
#include <QCommandLineParser>
#include <QComboBox>
#include <QDockWidget>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLocale>
#include <QMainWindow>
#include <QMessageBox>
#include <QProgressBar>
#include <QPixmap>
#include <QPushButton>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTableWidget>
#include <QTimer>
#include <QToolBar>
#include <QVBoxLayout>
#include <QVulkanInstance>
#include <QWindow>

#include <atomic>
#include <future>

using namespace GeoKernel3D;
using namespace GeoKernel::AI;

namespace
{
    constexpr uint32_t PreviewPoints = 250000;

    // The SDK's classification colours (Viewer3D PointStyle::Classification).
    QColor classColor(int code)
    {
        switch (code)
        {
        case 1: return QColor(230, 210, 160);
        case 2: return QColor(150, 105, 65);
        case 3: return QColor(70, 185, 80);
        case 4: return QColor(30, 145, 50);
        case 5: return QColor(15, 105, 30);
        case 6: return QColor(235, 95, 65);
        case 9: return QColor(50, 140, 240);
        case 17: return QColor(165, 60, 205);
        case 64: return QColor(0, 190, 200);
        default: return QColor(170, 170, 170);
        }
    }

    struct Loaded
    {
        std::shared_ptr<LasPointCloud> cloud;
        QString error;
    };

    struct Classified
    {
        AiPointCloudFileClassification result;
        QString provider;
        std::shared_ptr<LasPointCloud> preview;
        QString error;
    };
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    app.setApplicationName("PointCloudClassification");
    app.setWindowIcon(QIcon(":/icons/geokernel.ico"));
    QCommandLineParser arguments;
    arguments.addOptions({{"sample-archive", "Use this local sample ZIP instead of downloading it.", "zip"},
                          {"model-archive", "Use this local model ZIP instead of downloading it.", "zip"}});
    arguments.process(app);

    QVulkanInstance instance;
    instance.setApiVersion(QVersionNumber(1, 1, 0));
    if (!instance.create())
    {
        QMessageBox::critical(nullptr, "PointCloudClassification", "Vulkan could not be initialized.");
        return 1;
    }

    QMainWindow window;
    window.setWindowTitle("PointCloudClassification — GeoKernel");
    window.resize(1360, 860);
    auto* viewport = createModelPreviewWindow(&instance);
    auto* container = QWidget::createWindowContainer(viewport, &window);
    container->setFocusPolicy(Qt::StrongFocus);
    auto* stack = new QStackedWidget;
    auto* loading = new QLabel("Preparing the point cloud and the model…");
    loading->setAlignment(Qt::AlignCenter);
    stack->addWidget(loading);
    stack->addWidget(container);
    window.setCentralWidget(stack);
    ViewerController viewer(viewport);

    auto* dock = new QDockWidget("Classification", &window);
    dock->setFeatures(QDockWidget::NoDockWidgetFeatures);
    auto* panel = new QWidget;
    auto* layout = new QVBoxLayout(panel);
    dock->setWidget(panel);
    dock->setMinimumWidth(430);
    window.addDockWidget(Qt::LeftDockWidgetArea, dock);

    auto* title = new QLabel("<b>Zurich, swissSURFACE3D</b><br>300 × 300 m aerial LiDAR crop");
    title->setWordWrap(true);
    layout->addWidget(title);
    auto* provider = new QComboBox;
    provider->addItem("CPU", int(AiExecutionProvider::CPU));
    provider->addItem("CUDA (falls back to CPU)", int(AiExecutionProvider::CUDA));
    auto* classify = new QPushButton("Classify with AI");
    auto* cancel = new QPushButton("Cancel");
    auto* progress = new QProgressBar;
    progress->setRange(0, 100);
    progress->setValue(0);
    auto* display = new QComboBox;
    display->addItem("AI classes");
    display->addItem("Source classes (swisstopo)");
    display->addItem("Height");
    display->addItem("Intensity");
    auto row = [&](const QString& label, QWidget* widget) {
        auto* line = new QHBoxLayout;
        line->addWidget(new QLabel(label));
        line->addWidget(widget, 1);
        layout->addLayout(line);
    };
    row("Run on", provider);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(classify, 1);
    buttons->addWidget(cancel);
    layout->addLayout(buttons);
    layout->addWidget(progress);
    row("Display", display);
    auto* table = new QTableWidget(0, 5);
    table->setHorizontalHeaderLabels({"Class", "AI points", "Share", "Source points", "IoU"});
    table->verticalHeader()->setVisible(false);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    layout->addWidget(table, 1);
    auto* summary = new QLabel("Not classified yet.");
    summary->setWordWrap(true);
    summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(summary);
    auto* note = new QLabel(
        "The model labels every point; the preview shows 250,000 evenly sampled points, the same ones for the "
        "AI and the source classes. IoU compares with the provider's classes mapped to the model's classes "
        "(3/4/5 vegetation, 1 other). Point cloud: swisstopo swissSURFACE3D (free geodata, attribution "
        "required). Model: GeoKernel, trained on IGN FRACTAL (Etalab Open Licence 2.0).");
    note->setWordWrap(true);
    layout->addWidget(note);

    auto* toolbar = window.addToolBar("Navigation");
    toolbar->setMovable(false);
    QObject::connect(toolbar->addAction("Reset view"), &QAction::triggered, &window, [&] { viewer.resetCamera(); });
    QObject::connect(toolbar->addAction("Controls"), &QAction::triggered, &window, [&] {
        QMessageBox::information(&window, "Controls",
            "Left drag: pan\nWheel/right drag: zoom\nMiddle/Ctrl+left drag: orbit\nShift+left drag: look");
    });

    QString input, packagePath, output;
    std::shared_ptr<LasPointCloud> source, classified;
    std::future<Loaded> loadingSource;
    std::future<Classified> running;
    std::atomic_bool cancelled{false};
    std::atomic_int windowsDone{0}, windowsTotal{0};
    QTimer poll;
    poll.setInterval(100);

    auto showDisplay = [&] {
        try
        {
            const int choice = display->currentIndex();
            const auto& cloud = choice == 0 && classified ? classified : source;
            if (!cloud)
                return;
            const PointStyle style = choice <= 1 ? PointStyle::Classification : choice == 2 ? PointStyle::Height : PointStyle::Intensity;
            viewer.setPointPreview(*cloud, style);
        }
        catch (const std::exception& error)
        {
            window.statusBar()->showMessage(QString::fromUtf8(error.what()));
        }
    };
    auto busy = [&](bool on) {
        classify->setEnabled(!on && source);
        provider->setEnabled(!on);
        cancel->setEnabled(on);
    };
    busy(false);
    cancel->setEnabled(false);
    display->setCurrentIndex(1);

    auto fillTable = [&](const Classified& done) {
        const auto& classes = done.result.classification.classDefinitions;
        const auto& counts = done.result.classification.classCounts;
        const auto& evaluation = done.result.evaluation;
        const qint64 total = done.result.points;
        table->setRowCount(classes.size());
        for (int i = 0; i < classes.size(); ++i)
        {
            QPixmap swatch(14, 14);
            swatch.fill(classColor(classes[i].code));
            auto* name = new QTableWidgetItem(QIcon(swatch), QString("%1 (%2)").arg(classes[i].name).arg(classes[i].code));
            table->setItem(i, 0, name);
            auto number = [](qint64 value) { return QLocale().toString(value); };
            auto* points = new QTableWidgetItem(number(counts[i]));
            auto* share = new QTableWidgetItem(QString::number(total > 0 ? 100.0 * counts[i] / total : 0.0, 'f', 1) + " %");
            const bool present = evaluation.available && evaluation.referencePoints[i] > 0;
            auto* reference = new QTableWidgetItem(evaluation.available ? number(evaluation.referencePoints[i]) : "–");
            auto* iou = new QTableWidgetItem(present ? QString::number(evaluation.iou[i], 'f', 3) : "–");
            for (auto* item : {points, share, reference, iou})
                item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            table->setItem(i, 1, points);
            table->setItem(i, 2, share);
            table->setItem(i, 3, reference);
            table->setItem(i, 4, iou);
        }
        table->resizeColumnsToContents();
        table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        QString text = QString("%1 points in %2 windows on %3, %4 s.")
                           .arg(QLocale().toString(total))
                           .arg(done.result.classification.windows)
                           .arg(done.provider)
                           .arg(done.result.classification.elapsedMilliseconds / 1000.0, 0, 'f', 1);
        if (!done.result.classification.fallbackReason.isEmpty())
            text += " " + done.result.classification.fallbackReason;
        if (evaluation.available)
            text += QString("\nAgreement with the source classes: %1 % of points; mean IoU %2 over the %3 classes "
                            "the source contains.")
                        .arg(100.0 * evaluation.overallAccuracy, 0, 'f', 1)
                        .arg(evaluation.meanIou, 0, 'f', 3)
                        .arg(evaluation.meanIouClasses);
        summary->setText(text);
    };

    QObject::connect(&poll, &QTimer::timeout, &window, [&] {
        if (windowsTotal > 0)
            progress->setValue(windowsDone * 100 / windowsTotal);
        if (loadingSource.valid() && loadingSource.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            auto loaded = loadingSource.get();
            if (!loaded.cloud)
            {
                loading->setText("The point cloud could not be read.");
                QMessageBox::warning(&window, "PointCloudClassification", loaded.error);
            }
            else
            {
                source = std::move(loaded.cloud);
                stack->setCurrentWidget(container);
                showDisplay();
                viewer.resetCamera();
                window.statusBar()->showMessage(QString("Source: %1 points, preview %2.")
                                                    .arg(QLocale().toString(qulonglong(source->total)))
                                                    .arg(QLocale().toString(qulonglong(source->points.size()))));
            }
            busy(false);
        }
        if (running.valid() && running.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        {
            auto done = running.get();
            busy(false);
            if (!done.error.isEmpty())
            {
                progress->setValue(0);
                window.statusBar()->showMessage("Classification failed.");
                QMessageBox::warning(&window, "PointCloudClassification", done.error);
            }
            else if (done.result.classification.cancelled)
            {
                progress->setValue(0);
                window.statusBar()->showMessage("Classification cancelled; the source classes are unchanged.");
            }
            else
            {
                classified = std::move(done.preview);
                fillTable(done);
                display->setCurrentIndex(0);
                showDisplay();
                window.statusBar()->showMessage("Classified file: " + QDir::toNativeSeparators(output));
            }
        }
        if (!loadingSource.valid() && !running.valid())
            poll.stop();
    });

    QObject::connect(display, &QComboBox::currentIndexChanged, &window, [&] { showDisplay(); });
    QObject::connect(cancel, &QPushButton::clicked, &window, [&] {
        cancelled = true;
        cancel->setEnabled(false);
    });
    QObject::connect(classify, &QPushButton::clicked, &window, [&] {
        if (running.valid() || input.isEmpty())
            return;
        cancelled = false;
        windowsDone = 0;
        windowsTotal = 0;
        progress->setValue(0);
        busy(true);
        window.statusBar()->showMessage("Classifying every point…");
        AiSessionOptions session;
        session.provider = AiExecutionProvider(provider->currentData().toInt());
        session.fallbackToCpu = true;
        running = std::async(std::launch::async, [&, session] {
            Classified done;
            try
            {
                const AiPointCloudClassifier classifier(packagePath, session);
                done.provider = aiExecutionProviderName(classifier.provider());
                AiPointCloudClassifierOptions options;
                options.progress = [&](int completed, int total) {
                    windowsDone = completed;
                    windowsTotal = total;
                };
                options.isCancellationRequested = [&] { return cancelled.load(); };
                done.result = classifier.classifyFile(input, output, options);
                if (!done.result.classification.cancelled)
                    done.preview = std::make_shared<LasPointCloud>(readLasPoints(output, cancelled, PreviewPoints));
            }
            catch (const std::exception& error)
            {
                done.error = QString::fromUtf8(error.what());
            }
            return done;
        });
        poll.start();
    });

    window.show();
    QTimer::singleShot(0, &window, [&] {
        try
        {
            const QString sample = prepareAssets(readAssets(":/sample-assets.json"), arguments.value("sample-archive"), &window);
            packagePath = prepareAssets(readAssets(":/model-assets.json"), arguments.value("model-archive"), &window);
            input = QDir(sample).filePath("zurich_2677_1251_crop.laz");
            output = QDir(sample).filePath("classified/zurich_2677_1251_crop_ai.las");
            QDir().mkpath(QFileInfo(output).absolutePath());
        }
        catch (const std::exception& error)
        {
            loading->setText("Sample or model unavailable. Restart to retry.");
            QMessageBox::warning(&window, "PointCloudClassification", QString::fromUtf8(error.what()));
            return;
        }
        window.statusBar()->showMessage("Reading the point cloud preview…");
        loadingSource = std::async(std::launch::async, [&] {
            Loaded loaded;
            try
            {
                loaded.cloud = std::make_shared<LasPointCloud>(readLasPoints(input, cancelled, PreviewPoints));
            }
            catch (const std::exception& error)
            {
                loaded.error = QString::fromUtf8(error.what());
            }
            return loaded;
        });
        poll.start();
    });

    QTimer errors;
    errors.setInterval(1000);
    QObject::connect(&errors, &QTimer::timeout, &window, [&] {
        const auto d = viewer.renderDiagnostics();
        const auto m = viewer.modelState();
        QStringList messages{d.renderError, m.error};
        messages.removeAll(QString());
        if (!messages.empty())
            window.statusBar()->showMessage(messages.join(" | "));
    });
    errors.start();
    const int result = app.exec();
    cancelled = true;
    poll.stop();
    errors.stop();
    if (running.valid())
        running.get();
    if (loadingSource.valid())
        loadingSource.get();
    return result;
}
