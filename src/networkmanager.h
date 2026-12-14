#pragma once

#include <QFuture>
#include <QNetworkReply>
#include <QPointer>
#include <QSslCertificate>
#include <QThread>

#include <atomic>
#include <functional>

#include "downloadbufferjob.h"
#include "downloadfilejob.h"
#include "downloadimageandrescalejob.h"
#include "imagelink.h"
#include "imageprocessor.h"
#include "settings.h"
#include "task.h"

// Calls beforeRequest before every request it sends.
class NetworkAccessManager : public QNetworkAccessManager
{
public:
    NetworkAccessManager(std::function<void()> beforeRequest, QObject *parent)
        : QNetworkAccessManager(parent), beforeRequest(beforeRequest)
    {
    }

    // Answers the requests instead of the network, e.g. with recorded responses (tests/harness). send() sends
    // the request. Not set in the app.
    using Interceptor = std::function<QNetworkReply *(QNetworkAccessManager *manager, Operation op,
                                                      const QNetworkRequest &request,
                                                      const std::function<QNetworkReply *()> &send)>;
    inline static Interceptor interceptor;

protected:
    QNetworkReply *createRequest(Operation op, const QNetworkRequest &request, QIODevice *outgoingData) override
    {
        beforeRequest();
        auto send = [&]() { return QNetworkAccessManager::createRequest(op, request, outgoingData); };
        return interceptor ? interceptor(this, op, request, send) : send();
    }

private:
    std::function<void()> beforeRequest;
};

// The headers that the requests to some hosts need, e.g. the Referer of an image host.
class HeaderRules
{
public:
    // For the requests to domain and its subdomains. Later rules for the same header replace earlier ones.
    void add(const QString &domain, const QByteArray &name, const QByteArray &value);
    HttpHeaders forUrl(const QString &url) const;

private:
    struct Rule
    {
        QString domain;
        HttpHeader header;
    };
    QList<Rule> rules;
};

class NetworkManager : public QObject
{
    Q_OBJECT

public:
    explicit NetworkManager(QObject *parent = nullptr);
    ~NetworkManager();

    // A download into memory. The requests get the headers (besides a browser's User-Agent).
    QSharedPointer<DownloadBufferJob> download(DownloadRequest request);
    // A download into a file that is running already is reused. overwrite: see DownloadFileJob. The one with
    // a url is used by the harness only.
    QSharedPointer<DownloadFileJob> downloadAsFile(const QString &url, const QString &localPath,
                                                   const HttpHeaders &headers = {});
    QSharedPointer<DownloadFileJob> downloadAsFile(DownloadRequest request, const QString &localPath,
                                                   bool overwrite = false);
    // Downloads a page and saves it processed for the screen, with the headers of image. A download into the
    // same file that is running already is reused.
    QSharedPointer<DownloadFileJob> downloadAsScaledImage(const ImageLink &image, const QString &localPath,
                                                          const ImageRetries &retries = {});

    void setDownloadSettings(const QSize &size, Settings *settings);

    void addCookie(const QString &domain, const QByteArray &name, const QByteArray &value);

    // Blocks for up to 2 s per attempt when there is no connection.
    bool checkInternetConnection(int attempts = 1);
    // A connect or a check found no connection (or the WiFi was switched off), and no connect is running: the
    // downloads fail at once with Error::offline(), without a request. While a connect runs they wait for it.
    // Before the first connect or check it isn't offline (e.g. the harness).
    bool isOffline() const;
    // Whether error may be due to a missing connection: the download wasn't tried (offline), there is no
    // connection, or error is one without an answer and the connection is being checked (after a download got no
    // answer, e.g. the WiFi went out of range). Such errors aren't worth showing.
    bool mayBeOffline(const Error &error) const;

    // True while downloads are running or downloaded images are being processed.
    bool isBusy() const;

    // Connects on the WiFi thread, the WiFi scripts take seconds (half a minute without a DHCP answer, a minute
    // when the second attempt fails too). Emits wifiConnectFinished when done.
    void connectWifiAsync();
    bool isConnectingWifi() const;
    // On the WiFi thread too, after a connect that is still running (it doesn't try a second time). Emits
    // wifiDisconnectFinished when done.
    void disconnectWifiAsync();
    // After a standby of asleepMs (the WiFi stays on, nothing was downloading): the connections that Qt would have
    // closed meanwhile are closed too (see dropConnections()), e.g. the server's close may have been lost.
    void standbyEnded(qint64 asleepMs);

    // A download into the file is running (or waiting for a retry).
    bool isDownloading(const QString &localPath) const;
    // Whether a file is being downloaded into the directory (a path with a '/' at its end) or below it.
    bool isDownloadingInto(const QString &directory) const;


    // written on the WiFi thread
    std::atomic<bool> connected;

signals:
    // emitted on the WiFi thread
    void connectionStatusChanged(bool connected);
    void wifiConnectFinished(bool connected);
    // emitted on this thread
    void wifiDisconnectFinished();
    void activity();
    void downloadedImage(const QString &path, QSharedPointer<QImage> img);
    // a page couldn't be downloaded (after its retries; not when it couldn't be saved, was cancelled or wasn't
    // tried, offline), url: the one of its ImageLink
    void imageDownloadFailed(const QString &url);

private:
    QNetworkAccessManager *networkManager;
    ImageProcessor *imageProcessor;

    // Parsing the CA certificates takes a third of a second on the device, they are loaded in the background
    // and the first request waits for them.
    QFuture<QList<QSslCertificate>> certificates;
    bool certificatesApplied;
    void ensureCertificates();
    static QList<QSslCertificate> loadCertificates(const QString &certsPath);

    QSize imageRescaleSize;
    Settings *settings;

    // the running file downloads by their file
    QMap<QString, QWeakPointer<DownloadFileJob>> fileDownloads;
    QSharedPointer<DownloadFileJob> runningFileDownload(const QString &localPath);
    QSharedPointer<DownloadFileJob> startFileDownload(DownloadFileJob *job);

    // The WiFi scripts always run on the same thread, the platform plugin runs them with a QProcess that
    // belongs to the thread that used it first.
    QThread wifiThread;
    QObject *wifiWorker;
    std::atomic<bool> connectingWifi;
    // a suspend waits for the running connect, it shouldn't start another attempt
    std::atomic<bool> disconnectRequested;
    // the WiFi was switched on (by us, or it was connected): it has to be switched off for a suspend even when
    // there's no connection (no known network around, a failed check)
    std::atomic<bool> wifiEnabled;

    // After a download got no answer while connected, the connection is checked on the WiFi thread (at most
    // every 30 s, up to 3 attempts): connected and the WiFi icon follow when it's gone.
    QElapsedTimer lastConnectionCheck;
    std::atomic<bool> checkingConnection;
    // the last connect or check found no connection, or the WiFi was switched off (see isOffline())
    std::atomic<bool> checkedOffline;
    // the attempts of downloads that wait for the connect that runs
    struct WaitingAttempt
    {
        QPointer<DownloadJobBase> job;
        std::function<void()> attempt;
    };
    QList<WaitingAttempt> waitingForConnect;
    // Starts the job: at once, after the connect that runs, or not at all when offline (it fails). One that needs
    // no request (a file that is there) starts at once. Returns whether it starts.
    bool startJob(DownloadJobBase *job, bool needsRequest = true);
    // An attempt of job that sends a request (its start, a retry, a restart): at once, after the connect that runs,
    // or not at all when offline (the job fails). A retry that waits for the connect keeps its deadline.
    void startAttempt(DownloadJobBase *job, std::function<void()> attempt);
    void startWaitingJobs();
    // Checks the connection when the job gets no answer, and gates its later attempts like its start.
    void watchConnection(DownloadJobBase *job);
    void checkConnectionAsync();
    // no answer at all: no connection, or a timeout before one
    static bool isNoAnswer(const Error &error);

    bool connectWifi();
    // Closes the connections that Qt keeps open for the next requests, when they may be dead (the WiFi was off, a
    // long standby): a request on a dead one fails or gets no answer until its timeout, and the next one goes to the
    // same connection (HTTP/2). Qt would keep them for 2 minutes after the last request, but its clock stops while
    // the device sleeps (after a suspend of days they were still used). The requests that run on them fail
    // (Operation canceled) and are tried again.
    void dropConnections();
    QString fixUrl(const QString &url) const;
    void releaseFileDownload(const QString &localPath);
};
