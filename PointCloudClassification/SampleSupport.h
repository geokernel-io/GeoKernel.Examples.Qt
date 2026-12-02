#ifndef _SAMPLESUPPORT_H_
#define _SAMPLESUPPORT_H_

// Checksum-verified sample and model archives (sample-assets.json, model-assets.json):
// {"url", "archive", "cache", "bytes", "sha256", "files": {"relative/path": "sha256", ...}}.
// The archive is downloaded next to the application (data/), verified, extracted into
// data/<cache>/ and every listed file is verified before use. A local archive given on the
// command line (--sample-archive / --model-archive) replaces the download.

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProgressDialog>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QWidget>

#include <stdexcept>

inline QJsonObject readAssets(const QString& resource)
{
    QFile file(resource);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("Missing asset description " + resource.toStdString());
    return QJsonDocument::fromJson(file.readAll()).object();
}

inline QString sha256(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(&file);
    return QString::fromLatin1(hash.result().toHex());
}

inline QString dataRoot()
{
    return QDir(QCoreApplication::applicationDirPath()).absoluteFilePath(QStringLiteral("data"));
}

inline void download(const QUrl& url, const QString& target, QWidget* parent)
{
    QDir().mkpath(QFileInfo(target).absolutePath());
    QFile partial(target + QStringLiteral(".part"));
    if (!partial.open(QIODevice::WriteOnly))
        throw std::runtime_error("Cannot write the data folder next to the application.");
    QNetworkAccessManager manager;
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GeoKernel PointCloudClassification"));
    request.setTransferTimeout(60000);
    QNetworkReply* reply = manager.get(request);
    QProgressDialog progress(QStringLiteral("Downloading %1...").arg(QFileInfo(target).fileName()), QStringLiteral("Cancel"), 0, 100, parent);
    progress.setWindowModality(Qt::ApplicationModal);
    progress.setMinimumDuration(0);
    bool writeFailed = false;
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::readyRead, [&] {
        const auto bytes = reply->readAll();
        if (partial.write(bytes) != bytes.size())
        {
            writeFailed = true;
            reply->abort();
        }
    });
    QObject::connect(reply, &QNetworkReply::downloadProgress, [&](qint64 received, qint64 total) {
        if (total > 0)
            progress.setValue(static_cast<int>(received * 100 / total));
    });
    QObject::connect(&progress, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    partial.write(reply->readAll());
    partial.close();
    const QString error = writeFailed ? QStringLiteral("Could not write to disk.") : reply->errorString();
    const bool ok = reply->error() == QNetworkReply::NoError && !writeFailed;
    reply->deleteLater();
    if (!ok)
    {
        partial.remove();
        throw std::runtime_error(QStringLiteral("Download of %1 failed: %2").arg(url.toString(), error).toStdString());
    }
    QFile::remove(target);
    if (!partial.rename(target))
        throw std::runtime_error("Could not save the downloaded archive.");
}

inline bool filesVerified(const QJsonObject& assets, const QString& folder)
{
    const auto files = assets.value(QStringLiteral("files")).toObject();
    for (auto it = files.begin(); it != files.end(); ++it)
        if (sha256(QDir(folder).filePath(it.key())) != it.value().toString())
            return false;
    return !files.isEmpty();
}

// Returns data/<cache>/ with every listed file verified.
inline QString prepareAssets(const QJsonObject& assets, const QString& localArchive, QWidget* parent)
{
    const QString folder = QDir(dataRoot()).filePath(assets.value(QStringLiteral("cache")).toString());
    if (filesVerified(assets, folder))
        return folder;
    QString archive = localArchive;
    if (archive.isEmpty())
    {
        archive = QDir(dataRoot()).filePath(assets.value(QStringLiteral("archive")).toString());
        if (sha256(archive) != assets.value(QStringLiteral("sha256")).toString())
            download(QUrl(assets.value(QStringLiteral("url")).toString()), archive, parent);
    }
    if (sha256(archive) != assets.value(QStringLiteral("sha256")).toString())
        throw std::runtime_error(QStringLiteral("%1 does not match its published checksum.").arg(QFileInfo(archive).fileName()).toStdString());
    QDir(folder).removeRecursively();
    QDir().mkpath(folder);
    QProcess tar;
    tar.setWorkingDirectory(folder);
#ifdef Q_OS_WIN
    tar.start(QStandardPaths::findExecutable(QStringLiteral("tar")), {QStringLiteral("-xf"), QDir::toNativeSeparators(archive)});
#else
    tar.start(QStandardPaths::findExecutable(QStringLiteral("unzip")), {QStringLiteral("-o"), archive, QStringLiteral("-d"), folder});
#endif
    if (!tar.waitForFinished(300000) || tar.exitStatus() != QProcess::NormalExit || tar.exitCode() != 0)
        throw std::runtime_error(QStringLiteral("Could not extract %1.").arg(QFileInfo(archive).fileName()).toStdString());
    if (!filesVerified(assets, folder))
        throw std::runtime_error(QStringLiteral("The files of %1 do not match their checksums.").arg(QFileInfo(archive).fileName()).toStdString());
    if (localArchive.isEmpty())
        QFile::remove(archive);
    return folder;
}

#endif
