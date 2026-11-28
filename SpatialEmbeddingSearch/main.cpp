// Spatial embedding search â€” find places that look alike, but only in one CRS, one area and one time
// span. All application C++ is here.
//
//   AlphaEarth embeddings of the Netherlands (2018 / 2021 / 2024, 1 km, two UTM zones; GeoKernel.SampleData)
//     â”€â–º SpatialEmbeddingIndex (HNSW): 227 424 records, each with its extent, CRS and year
//     â”€â–º query: a seed cell's embedding + CRS + extent + years â”€â–º matches and what each filter rejected
//
// The index never mixes coordinate systems: a query in EPSG:32631 only sees records in EPSG:32631, so
// extents are always compared in the same CRS. Results never come from outside the filters.
#include "ModelDownload.h"
#include "CoordinateSystems/CoordinateSystemFactory.h"
#include "CoordinateSystems/CoordinateTransformer.h"
#include "Layers/GisLayerStyle.h"
#include "Layers/GisLayerVector.h"
#include "Semantic/SpatialEmbeddingIndex.h"
#include "Shapes/GisShapePolygon.h"
#include "Viewer/GisViewer.h"
#include <QtWidgets>
#include <atomic>
#include <memory>

using namespace GeoKernel::Viewer;
using namespace GeoKernel::Core::Semantic;
using GeoKernel::Core::CoordinateSystems::CoordinateSystemFactory;
using GeoKernel::Core::CoordinateSystems::CoordinateTransformer;
using GeoKernel::Core::Layers::GisLayer;
using GeoKernel::Core::Layers::GisLayerVector;
using GeoKernel::Core::Shapes::GisExtent;
using GeoKernel::Core::Shapes::GisShapePoint;
using GeoKernel::Core::Shapes::GisShapePolygon;
using GeoKernel::Core::Shapes::GisShapeType;
using GeoKernel::Core::Temporal::TemporalRange;

namespace
{
    struct Grid
    {
        int year = 0;
        QString crs;
        double originX = 0, originY = 0, cellSize = 0;
        int width = 0, height = 0;
        qint64 offset = 0;
        GisExtent cell(int column, int row) const
        {
            const double x = originX + column * cellSize, y = originY - row * cellSize;
            return GisExtent(x, y - cellSize, x + cellSize, y);
        }
    };

    struct Data
    {
        QString directory;
        QJsonObject meta;
        QByteArray bytes;  // embeddings.bin
        QVector<Grid> grids;
        int scale = 127;
        const Grid* grid(int year, const QString& crs) const
        {
            for (const auto& g : grids)
                if (g.year == year && g.crs == crs)
                    return &g;
            return nullptr;
        }
        // The embedding of a cell, or empty without data.
        QVector<float> embedding(const Grid& g, int column, int row) const
        {
            const auto* cell = reinterpret_cast<const qint8*>(bytes.constData() + g.offset + (qint64(row) * g.width + column) * 64);
            QVector<float> v(64);
            bool any = false;
            for (int i = 0; i < 64; ++i)
            {
                any = any || cell[i] != -128;
                v[i] = cell[i] / float(scale);
            }
            return any ? v : QVector<float>{};
        }
    };

    TemporalRange yearsRange(int first, int last)
    {
        return {QDateTime(QDate(first, 1, 1), QTime(0, 0), QTimeZone::UTC), QDateTime(QDate(last + 1, 1, 1), QTime(0, 0), QTimeZone::UTC)};
    }

    QString thousands(qint64 value) { return QLocale(QLocale::English).toString(value); }
}

class Window final : public QMainWindow
{
  public:
    GisViewer* viewer = new GisViewer(this);
    Data data;
    std::unique_ptr<SpatialEmbeddingIndex> index;
    QComboBox* place = new QComboBox;
    QComboBox* seedYear = new QComboBox;
    QComboBox* crs = new QComboBox;
    QComboBox* area = new QComboBox;
    QComboBox* fromYear = new QComboBox;
    QComboBox* toYear = new QComboBox;
    QSpinBox* maximum = new QSpinBox;
    QPushButton* searchButton = new QPushButton("Search");
    QLabel* stats = new QLabel;
    QListWidget* matches = new QListWidget;
    QLabel* status = new QLabel("Preparing the Netherlands AlphaEarth embeddings (14 MB on the first run)â€¦");
    QProgressBar* progress = new QProgressBar;
    QJsonObject catalog;
    QString backgroundYear;
    SpatialEmbeddingQueryResult last;
    std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
    QThread* worker = nullptr;
    QString screenshot;  // --screenshot <png>: run the checks, save this window and a summary, quit
    QStringList summary;

    Window()
    {
        resize(1460, 920);
        setWindowTitle("Spatial embedding search â€” GeoKernel");
        setWindowIcon(QIcon(":/geokernel.ico"));
        setCentralWidget(viewer);
        viewer->setActiveTool(GisViewerTool::Pan);
        QFile assets(":/embedding-search-assets.json");
        Sam3Download::require(assets.open(QIODevice::ReadOnly), "Missing pinned asset catalog");
        catalog = QJsonDocument::fromJson(assets.readAll()).object();

        auto body = new QWidget;
        auto side = new QVBoxLayout(body);
        auto query = new QGroupBox("Query");
        auto form = new QFormLayout(query);
        form->addRow("Look for places like", place);
        form->addRow("Seed year", seedYear);
        form->addRow("Search in CRS", crs);
        form->addRow("Extent", area);
        auto years = new QHBoxLayout;
        years->addWidget(fromYear);
        years->addWidget(new QLabel("to"));
        years->addWidget(toYear);
        form->addRow("Years", years);
        maximum->setRange(1, 200);
        maximum->setValue(20);
        form->addRow("Matches", maximum);
        form->addRow(searchButton);
        side->addWidget(query);
        auto statsBox = new QGroupBox("Filters");
        auto statsLayout = new QVBoxLayout(statsBox);
        stats->setWordWrap(true);
        stats->setTextFormat(Qt::RichText);
        stats->setText("Search to see how many records each filter rejected.");
        statsLayout->addWidget(stats);
        side->addWidget(statsBox);
        side->addWidget(new QLabel("Matches (click to zoom):"));
        side->addWidget(matches, 1);
        side->addWidget(progress);
        status->setWordWrap(true);
        side->addWidget(status);
        auto credit = new QLabel("The AlphaEarth Foundations Satellite Embedding dataset is produced by Google and Google DeepMind "
                                 "(CC BY 4.0); 2018, 2021 and 2024 layers, Source Cooperative mirror, resampled to 1 km by GeoKernel.");
        credit->setWordWrap(true);
        credit->setStyleSheet("color: #666");
        side->addWidget(credit);
        auto dock = new QDockWidget("Spatial embedding search", this);
        dock->setWidget(body);
        dock->setMinimumWidth(400);
        addDockWidget(Qt::LeftDockWidgetArea, dock);
        for (auto* w : std::initializer_list<QWidget*>{place, seedYear, crs, area, fromYear, toYear, maximum, searchButton})
            w->setEnabled(false);

        connect(place, &QComboBox::currentIndexChanged, this, [this] { fillSeedYears(); });
        connect(crs, &QComboBox::currentIndexChanged, this, [this] { fillExtents(); });
        connect(searchButton, &QPushButton::clicked, this, [this] { search(); });
        connect(matches, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) { zoomToMatch(matches->row(item)); });
        prepare();
    }

    static QString cacheRoot()
    {
        return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)).filePath("GeoKernel/examples");
    }

    // Download (once) and build the index on a worker thread; the window stays responsive.
    void prepare()
    {
        auto stop = [flag = cancelled] { return flag->load(); };
        auto report = [this](int value, const QString& text) {
            QMetaObject::invokeMethod(this, [this, value, text] { progress->setValue(value); status->setText(text); }, Qt::QueuedConnection);
        };
        auto error = std::make_shared<QString>();
        auto built = std::make_shared<std::unique_ptr<SpatialEmbeddingIndex>>();
        auto loaded = std::make_shared<Data>();
        auto pinned = catalog;
        worker = QThread::create([=] {
            try
            {
                const auto manifest = Sam3Download::ensure(pinned, "embeddings", cacheRoot(), stop, report);
                *loaded = load(QFileInfo(manifest).absolutePath());
                *built = buildIndex(*loaded, report, stop);
            }
            catch (const std::exception& e)
            {
                *error = QString::fromUtf8(e.what());
            }
        });
        connect(worker, &QThread::finished, this, [=] {
            worker->deleteLater();
            worker = nullptr;
            if (!error->isEmpty() || !*built)
            {
                status->setText(error->isEmpty() ? QStringLiteral("Cancelled.") : *error);
                return;
            }
            data = std::move(*loaded);
            index = std::move(*built);
            ready();
        });
        worker->start();
    }

    static Data load(const QString& directory)
    {
        Data d;
        d.directory = directory;
        QFile json(QDir(directory).filePath("embeddings.json")), bin(QDir(directory).filePath("embeddings.bin"));
        if (!json.open(QIODevice::ReadOnly) || !bin.open(QIODevice::ReadOnly))
            throw std::runtime_error("The embedding files are missing");
        d.meta = QJsonDocument::fromJson(json.readAll()).object();
        d.bytes = bin.readAll();
        d.scale = d.meta.value("scale").toInt(127);
        for (const auto& value : d.meta.value("grids").toArray())
        {
            const auto g = value.toObject();
            d.grids.append({g.value("year").toInt(), g.value("crs").toString(), g.value("originX").toDouble(), g.value("originY").toDouble(),
                            g.value("cellSize").toDouble(), g.value("width").toInt(), g.value("height").toInt(), g.value("offset").toInteger()});
        }
        return d;
    }

    // One record per cell with data: its 1 km extent in the zone's CRS and the year as time range.
    static std::unique_ptr<SpatialEmbeddingIndex> buildIndex(const Data& d, const std::function<void(int, const QString&)>& report,
                                                             const std::function<bool()>& stop)
    {
        SpatialEmbeddingIndexOptions options;
        options.dimensions = 64;
        options.efConstruction = 64;  // faster build; queries stay above 0.95 recall@10 on this set
        auto index = std::make_unique<SpatialEmbeddingIndex>(options);
        const qint64 total = d.meta.value("records").toInteger();
        qint64 added = 0;
        QElapsedTimer timer;
        timer.start();
        for (const auto& g : d.grids)
        {
            const auto range = yearsRange(g.year, g.year);
            const auto zone = g.crs.right(2);
            for (int row = 0; row < g.height; ++row)
            {
                if (stop())
                    return {};
                for (int column = 0; column < g.width; ++column)
                {
                    auto v = d.embedding(g, column, row);
                    if (v.isEmpty())
                        continue;
                    index->add({QString("%1-%2-%3-%4").arg(g.year).arg(zone).arg(column).arg(row), std::move(v), g.cell(column, row), g.crs, range,
                                QVariantMap{{"year", g.year}, {"column", column}, {"row", row}}});
                    ++added;
                }
                if (row % 32 == 0)
                    report(int(100 * added / std::max<qint64>(1, total)), QString("Building the index: %1 of %2 recordsâ€¦").arg(thousands(added), thousands(total)));
            }
        }
        report(100, QString("Index built: %1 records in %2 s.").arg(thousands(added)).arg(timer.elapsed() / 1000.0, 0, 'f', 1));
        return index;
    }

    void ready()
    {
        for (const auto& value : data.meta.value("places").toArray())
        {
            const auto p = value.toObject();
            place->addItem(QString("%1 â€” %2").arg(p.value("name").toString(), p.value("note").toString()), p);
        }
        crs->addItem("EPSG:32631 â€” UTM 31N, west of 6Â° E", "EPSG:32631");
        crs->addItem("EPSG:32632 â€” UTM 32N, east of 6Â° E", "EPSG:32632");
        for (const int year : {2018, 2021, 2024})
        {
            fromYear->addItem(QString::number(year), year);
            toYear->addItem(QString::number(year), year);
        }
        fromYear->setCurrentIndex(2);
        toYear->setCurrentIndex(2);
        fillSeedYears();
        fillExtents();
        for (auto* w : std::initializer_list<QWidget*>{place, seedYear, crs, area, fromYear, toYear, maximum, searchButton})
            w->setEnabled(true);
        addBackgrounds();
        showBackground(2024);
        viewer->setViewExtent(GisExtent(0, 300000, 300000, 625000));
        status->setText(QString("Ready: %1 records (3 years Ã— 2 UTM zones). Pick a place, a CRS, an extent and years, then Search.")
                            .arg(thousands(qint64(index->size()))));
        if (!screenshot.isEmpty())
            QTimer::singleShot(300, this, [this] { runChecks(); });
    }

    void fillSeedYears()
    {
        const auto p = place->currentData().toJsonObject();
        seedYear->clear();
        for (const auto& year : p.value("years").toArray())
            seedYear->addItem(QString::number(year.toInt()), year.toInt());
        seedYear->setCurrentIndex(seedYear->count() - 1);
    }

    void fillExtents()
    {
        area->clear();
        for (const auto& value : data.meta.value("extents").toArray())
        {
            const auto e = value.toObject();
            if (e.value("crs").toString() == crs->currentData().toString())
                area->addItem(e.value("name").toString(), e);
        }
    }

    // The map is in RD New (EPSG:28992), the CRS of the previews; the three previews are added once,
    // at the bottom, and only the one of the last year of the time filter is visible.
    void addBackgrounds()
    {
        viewer->setCoordinateSystem(CoordinateSystemFactory::fromEpsg(28992));
        for (const int year : {2018, 2021, 2024})
        {
            QString error;
            if (!viewer->addLayerFromPath(QDir(data.directory).filePath(QString("preview_%1.tif").arg(year)), &error))
                status->setText("Cannot open the preview: " + error);
            else if (auto* layer = viewer->mapLayerAt(0))
                layer->setOpacity(0.75);
        }
    }

    void showBackground(int year)
    {
        const auto name = QString("preview_%1").arg(year);
        for (int i = 0; i < viewer->layerCount(); ++i)
            if (auto* layer = viewer->mapLayerAt(i); layer && layer->name().startsWith("preview_"))
                layer->setVisible(layer->name() == name);
        backgroundYear = name;
    }

    // A polygon layer in a UTM zone; the viewer projects it onto the map.
    void showCells(const QString& name, const QString& crsName, const QVector<GisExtent>& cells, const QString& fill, int fillOpacity, const QString& line, float width)
    {
        viewer->removeLayerByName(name);
        if (cells.isEmpty())
            return;
        auto layer = GisLayerVector::createInMemory(name, GisShapeType::Polygon);
        layer->setCoordinateSystem(CoordinateSystemFactory::fromEpsg(crsName.mid(5).toInt()));
        for (const auto& e : cells)
        {
            auto polygon = std::make_unique<GisShapePolygon>();
            polygon->parts().append({GisShapePoint(e.xMin(), e.yMin()), GisShapePoint(e.xMax(), e.yMin()), GisShapePoint(e.xMax(), e.yMax()),
                                     GisShapePoint(e.xMin(), e.yMax()), GisShapePoint(e.xMin(), e.yMin())});
            layer->addShape(std::move(polygon));
        }
        auto& style = layer->style();
        style.setFillColor(fill);
        style.setFillOpacity(fillOpacity);
        style.setLineColor(line);
        style.setLineWidth(width);
        viewer->addLayer(std::unique_ptr<GisLayer>(layer.release()));
    }

    struct Request
    {
        QJsonObject place;
        int seedYear = 2024;
        QString crs;
        QJsonObject extent;
        int fromYear = 2024, toYear = 2024;
        int maximum = 20;
    };

    Request currentRequest() const
    {
        return {place->currentData().toJsonObject(), seedYear->currentData().toInt(), crs->currentData().toString(),
                area->currentData().toJsonObject(), std::min(fromYear->currentData().toInt(), toYear->currentData().toInt()),
                std::max(fromYear->currentData().toInt(), toYear->currentData().toInt()), maximum->value()};
    }

    void search() { run(currentRequest()); }

    // The query: the seed cell's embedding with the CRS, extent and time filters.
    bool run(const Request& r)
    {
        const auto* seedGrid = data.grid(r.seedYear, r.place.value("crs").toString());
        if (!seedGrid)
            return false;
        const int column = r.place.value("column").toInt(), row = r.place.value("row").toInt();
        SpatialEmbeddingQuery query;
        query.embedding = data.embedding(*seedGrid, column, row);
        const auto e = r.extent.value("extent").toArray();
        query.extent = GisExtent(e[0].toDouble(), e[1].toDouble(), e[2].toDouble(), e[3].toDouble());
        query.coordinateSystem = r.crs;
        query.timeRange = yearsRange(r.fromYear, r.toYear);
        query.maximumResults = r.maximum;
        QElapsedTimer timer;
        timer.start();
        last = index->query(query);
        const double ms = timer.nsecsElapsed() / 1e6;

        // What the filters did, in the words of the result.
        const bool crossCrs = r.place.value("crs").toString() != r.crs;
        stats->setText(QString("<b>%1 matches</b> in %2 ms among %3 records.<br>"
                               "Similarity evaluated: %4%5<br>"
                               "Rejected by the CRS filter (not %6): <b>%7</b><br>"
                               "Rejected by the extent filter (outside %8): <b>%9</b><br>"
                               "Rejected by the time filter (not %10â€“%11): <b>%12</b><br>"
                               "%13")
                           .arg(last.matches.size()).arg(ms, 0, 'f', 1).arg(thousands(qint64(index->size())))
                           .arg(thousands(last.candidatesExamined), last.candidateBudgetReached ? QStringLiteral(" (evaluation budget reached)") : QString())
                           .arg(r.crs).arg(thousands(last.crsRejected))
                           .arg(r.extent.value("name").toString().toHtmlEscaped()).arg(thousands(last.spatialRejected))
                           .arg(r.fromYear).arg(r.toYear).arg(thousands(last.temporalRejected))
                           .arg(crossCrs ? QString("The seed is a cell in %1; its embedding is compared with records in %2, never its extent.")
                                              .arg(r.place.value("crs").toString(), r.crs)
                                         : QString("Every match shares the query's CRS, intersects its extent and lies in its years.")));
        matches->clear();
        QVector<GisExtent> cells;
        for (int i = 0; i < last.matches.size(); ++i)
        {
            const auto& m = last.matches[i];
            matches->addItem(QString("#%1  %2  similarity %3  (%4)").arg(i + 1).arg(m.metadata.value("year").toInt())
                                 .arg(m.similarity, 0, 'f', 3).arg(m.id));
            cells.append(m.extent);
        }
        showBackground(r.toYear);
        showCells("Query extent", r.crs, {query.extent}, "#ffd400", 0, "#ffd400", 2.0f);
        showCells("Matches", r.crs, cells, "#e31a1c", 230, "#7f0000", 1.6f);
        showCells("Seed", r.place.value("crs").toString(), {seedGrid->cell(column, row)}, "#1f78b4", 255, "#ffffff", 1.2f);
        viewer->refreshLayers();
        status->setText(QString("Seed: %1, %2 (cell %3, %4 in %5).").arg(r.place.value("name").toString()).arg(r.seedYear).arg(column).arg(row)
                            .arg(r.place.value("crs").toString()));

        // The guarantee: nothing comes from outside the filters.
        bool inside = true;
        for (const auto& m : last.matches)
        {
            const int year = m.metadata.value("year").toInt();
            inside = inside && m.coordinateSystem == r.crs && year >= r.fromYear && year <= r.toYear && m.extent.intersects(query.extent);
        }
        return inside && !last.matches.isEmpty();
    }

    void zoomToMatch(int i)
    {
        if (i < 0 || i >= last.matches.size())
            return;
        // The match is in a UTM zone, the map in RD New (the preview's CRS).
        const auto& m = last.matches[i];
        try
        {
            CoordinateTransformer toMap(*CoordinateSystemFactory::fromEpsg(m.coordinateSystem.mid(5).toInt()), *CoordinateSystemFactory::fromEpsg(28992));
            const auto e = toMap.transformBounds(m.extent);
            const double x = (e.xMin() + e.xMax()) / 2, y = (e.yMin() + e.yMax()) / 2;
            viewer->setViewExtent(GisExtent(x - 8000, y - 8000, x + 8000, y + 8000));
        }
        catch (const std::exception& error)
        {
            status->setText(QString::fromUtf8(error.what()));
        }
    }

    // --screenshot: three searches that each show one filter, with the guarantee checked.
    void runChecks()
    {
        auto find = [this](const QString& key, const QString& name, const QString& crsName = {}) {
            for (const auto& value : data.meta.value(key).toArray())
            {
                const auto o = value.toObject();
                if (o.value("name").toString() == name && (crsName.isEmpty() || o.value("crs").toString() == crsName))
                    return o;
            }
            return QJsonObject{};
        };
        struct Check { const char* label; Request request; };
        const auto solar = find("places", "Solar park");
        const Check checks[] = {
            {"time: solar park 2024, zone 31, 2018 only", {solar, 2024, "EPSG:32631", find("extents", "Whole zone 31 (west of 6Â° E)"), 2018, 2018, 20}},
            {"extent: greenhouses 2024, zone 31, Randstad, all years", {find("places", "Greenhouses"), 2024, "EPSG:32631", find("extents", "Randstad"), 2018, 2024, 20}},
            {"crs: solar park 2024 (zone 31) searched in zone 32, Groningen and Drenthe, 2024", {solar, 2024, "EPSG:32632", find("extents", "Groningen and Drenthe"), 2024, 2024, 20}},
        };
        bool all = true;
        for (const auto& check : checks)
        {
            const bool ok = run(check.request);
            all = all && ok;
            summary.append(QString("%1: %2 â€” %3 matches, best %4, rejected crs %5 / extent %6 / time %7")
                               .arg(check.label).arg(ok ? "ok" : "FAILED").arg(last.matches.size())
                               .arg(last.matches.isEmpty() ? 0.0 : last.matches[0].similarity, 0, 'f', 3)
                               .arg(last.crsRejected).arg(last.spatialRejected).arg(last.temporalRejected));
        }
        // Leave the cross-CRS search on screen, with its controls.
        crs->setCurrentIndex(1);
        area->setCurrentIndex(area->findText("Groningen and Drenthe"));
        viewer->setViewExtent(GisExtent(150000, 470000, 290000, 625000));
        QTimer::singleShot(2500, this, [this, all] {
            grab().save(screenshot);
            QFile text(screenshot + ".txt");
            if (text.open(QIODevice::WriteOnly | QIODevice::Text))
                text.write((summary.join('\n') + '\n').toUtf8());
            QApplication::exit(all ? 0 : 2);
        });
    }

  protected:
    void closeEvent(QCloseEvent* event) override
    {
        cancelled->store(true);
        if (worker)
            worker->wait();
        event->accept();
    }
};

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    QApplication::setApplicationName("SpatialEmbeddingSearch");
    Window window;
    if (const auto arguments = QApplication::arguments(); arguments.size() == 3 && arguments[1] == "--screenshot")
        window.screenshot = arguments[2];
    window.show();
    return app.exec();
}
