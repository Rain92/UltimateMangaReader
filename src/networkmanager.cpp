#include "networkmanager.h"

#include <QtConcurrent>

#include "device.h"
#include "greyscaleimage.h"
#include "utils.h"

NetworkManager::NetworkManager(QObject *parent)
    : QObject(parent),
      connected(false),
      networkManager(new NetworkAccessManager([this]() { ensureCertificates(); }, this)),
      imageProcessor(new ImageProcessor(this)),
      certificates(),
      certificatesApplied(false),
      settings(nullptr),
      fileDownloads(),
      wifiThread(),
      wifiWorker(new QObject()),
      connectingWifi(false),
      disconnectRequested(false),
      wifiEnabled(false),
      lastConnectionCheck(),
      checkingConnection(false),
      checkedOffline(false),
      waitingForConnect()
{
    wifiThread.setObjectName("wifi");
    wifiWorker->moveToThread(&wifiThread);
    connect(&wifiThread, &QThread::finished, wifiWorker, &QObject::deleteLater);
    wifiThread.start();

    // (emitted on this thread)
    connect(this, &NetworkManager::wifiConnectFinished, this, &NetworkManager::startWaitingJobs);

    // the certificates of the device (without: the ones of the system), loaded only while the cpu is idle: the
    // start of the app would wait for it otherwise (single core)
    QString sslCertPath = Device::get().caCertificatesPath();
    certificatesApplied = sslCertPath.isEmpty();
    if (!sslCertPath.isEmpty())
    {
        QThread *guiThread = QThread::currentThread();
        certificates = QtConcurrent::run(
            [sslCertPath, guiThread]()
            {
                // waiting for a task that didn't start yet runs it on the waiting thread
                bool background = QThread::currentThread() != guiThread;
                if (background)
                    setIdleThreadPriority(true);
                auto list = loadCertificates(sslCertPath);
                if (background)
                    setIdleThreadPriority(false);
                return list;
            });
    }
}

NetworkManager::~NetworkManager()
{
    // a running connect finishes its attempt first, without a second one
    disconnectRequested = true;
    wifiThread.quit();
    wifiThread.wait();
}

void NetworkManager::connectWifiAsync()
{
    if (connectingWifi.exchange(true))
        return;
    disconnectRequested = false;

    QMetaObject::invokeMethod(
        wifiWorker,
        [this]()
        {
            bool ok = connectWifi();
            connectingWifi = false;
            QMetaObject::invokeMethod(
                this, [this, ok]() { emit wifiConnectFinished(ok); }, Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

void NetworkManager::dropConnections()
{
    networkManager->clearConnectionCache();
}

void NetworkManager::standbyEnded(qint64 asleepMs)
{
    // Qt closes a connection 2 minutes after its last request
    const qint64 connectionExpiryMs = 120 * 1000;
    if (asleepMs >= connectionExpiryMs)
        dropConnections();
}

bool NetworkManager::isConnectingWifi() const
{
    return connectingWifi;
}

bool NetworkManager::connectWifi()
{
    if (QNetworkProxy::applicationProxy().type() != QNetworkProxy::NoProxy)
    {
        QNetworkProxy proxy;
        proxy.setType(QNetworkProxy::applicationProxy().type());
        proxy.setHostName(QNetworkProxy::applicationProxy().hostName());
        proxy.setPort(QNetworkProxy::applicationProxy().port());
        QNetworkProxy::setApplicationProxy(proxy);
        qDebug() << "***Using proxy:\t" << QNetworkProxy::applicationProxy().hostName() << ":"
                 << QNetworkProxy::applicationProxy().port()
                 << " type:" << QNetworkProxy::applicationProxy().type();
    }

    if (!checkInternetConnection())
    {
        qDebug() << "Connecting to Wifi...";
        QElapsedTimer t;
        t.start();
        wifiEnabled = true;
        // the ones from before the WiFi was off or lost: before the app is online again (the downloads wait for
        // the connect meanwhile, the ones that ran before are tried again)
        QMetaObject::invokeMethod(this, [this]() { dropConnections(); }, Qt::QueuedConnection);
        // The association can take longer than the DHCP client waits (30 s), e.g. after Nickel was quit while
        // it switched the WiFi off. It goes on meanwhile, the second attempt then gets the address in seconds.
        for (int attempt = 0; attempt < 2 && !connected && !disconnectRequested; attempt++)
        {
            if (attempt > 0)
                qDebug() << "Connecting to Wifi again...";
            Device::get().enableWifi();
            checkInternetConnection();
        }
        qDebug() << "Connected" << (connected ? "successfully" : "unsuccessfully") << "in" << t.elapsed()
                 << "ms.";
    }
    else
    {
        wifiEnabled = true;
        qDebug() << "Already connected to Wifi.";
    }

    return connected;
}

void NetworkManager::disconnectWifiAsync()
{
    disconnectRequested = true;
    QMetaObject::invokeMethod(
        wifiWorker,
        [this]()
        {
            if (connected || wifiEnabled)
            {
                QElapsedTimer t;
                t.start();
                Device::get().disableWifi();
                qDebug() << "Disconnected in" << t.elapsed() << "ms.";

                wifiEnabled = false;
                checkedOffline = true;
                if (connected.exchange(false))
                    emit connectionStatusChanged(false);
            }
            QMetaObject::invokeMethod(
                this,
                [this]()
                {
                    dropConnections();
                    emit wifiDisconnectFinished();
                },
                Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}

bool NetworkManager::checkInternetConnection(int attempts)
{
    bool oldstatus = connected;
    qDebug() << "Checking internet connection...";
    bool ok = Device::get().testInternetConnection(2);
    // (a disconnect that was asked for meanwhile doesn't wait for the others)
    for (int i = 1; i < attempts && !ok && !disconnectRequested; i++)
        ok = Device::get().testInternetConnection(2);
    connected = ok;
    checkedOffline = !connected;
    if (oldstatus != connected)
        emit connectionStatusChanged(connected);

    return connected;
}

bool NetworkManager::isNoAnswer(const Error &error)
{
    return (error.code == Error::Network || error.code == Error::Timeout) && error.httpStatus == 0;
}

bool NetworkManager::isOffline() const
{
    return checkedOffline && !connectingWifi;
}

bool NetworkManager::mayBeOffline(const Error &error) const
{
    // in this order: a check writes connected before it ends
    bool checking = checkingConnection;
    return error.code == Error::Offline || !connected || (checking && isNoAnswer(error));
}

bool NetworkManager::startJob(DownloadJobBase *job, bool needsRequest)
{
    if (needsRequest)
        startAttempt(job, [job]() { job->start(); });
    else
        job->start();
    return !job->hasFailed();
}

void NetworkManager::startAttempt(DownloadJobBase *job, std::function<void()> attempt)
{
    if (isOffline())
        job->fail(Error::offline());
    else if (connectingWifi)
        waitingForConnect.append({job, std::move(attempt)});
    else
        attempt();
}

void NetworkManager::startWaitingJobs()
{
    // (they wait again if another connect started meanwhile)
    const auto waiting = std::exchange(waitingForConnect, {});
    for (const auto &entry : waiting)
        if (entry.job && !entry.job->isFinished())
            startAttempt(entry.job, entry.attempt);
}

void NetworkManager::watchConnection(DownloadJobBase *job)
{
    // its retries and restarts too
    job->attemptGate = [self = QPointer<NetworkManager>(this)](DownloadJobBase *job, std::function<void()> attempt)
    {
        if (self)
            self->startAttempt(job, std::move(attempt));
        else
            attempt();
    };

    connect(job, &DownloadJobBase::downloadError, this,
            [this, job]()
            {
                if (isNoAnswer(job->error))
                    checkConnectionAsync();
            });
}

void NetworkManager::checkConnectionAsync()
{
    // without a connection there's nothing to notice, a connect checks it anyway
    if (!connected || connectingWifi || checkingConnection)
        return;
    const qint64 minCheckIntervalMs = 30 * 1000;
    if (lastConnectionCheck.isValid() && lastConnectionCheck.elapsed() < minCheckIntervalMs)
        return;

    lastConnectionCheck.start();
    checkingConnection = true;
    QMetaObject::invokeMethod(
        wifiWorker,
        [this]()
        {
            // not after a disconnect that came first. One lost answer mustn't make the app offline: it stays so
            // until the user connects again
            if (connected)
                checkInternetConnection(3);
            checkingConnection = false;
        },
        Qt::QueuedConnection);
}

bool NetworkManager::isBusy() const
{
    return DownloadJobBase::activeReplies() > 0 || imageProcessor->isBusy();
}

bool NetworkManager::isDownloading(const QString &localPath) const
{
    auto job = fileDownloads.value(localPath).toStrongRef();
    return job && !job->isFinished();
}

bool NetworkManager::isDownloadingInto(const QString &directory) const
{
    for (auto it = fileDownloads.lowerBound(directory); it != fileDownloads.cend() && it.key().startsWith(directory);
         ++it)
        if (auto job = it.value().toStrongRef(); job && !job->isFinished())
            return true;
    return false;
}

QString NetworkManager::fixUrl(const QString &url) const
{
    // protocol relative, all sources are https sites
    if (url.startsWith("//"))
        return "https:" + url;

    return url;
}

void NetworkManager::releaseFileDownload(const QString &localPath)
{
    // only remove the entry if it wasn't replaced by a newer job for the same file
    auto it = fileDownloads.find(localPath);
    if (it != fileDownloads.end() && it.value().isNull())
        fileDownloads.erase(it);
}

QSharedPointer<DownloadBufferJob> NetworkManager::download(DownloadRequest request)
{
    request.url = fixUrl(request.url);

    qDebug() << (request.headOnly ? "Requesting headers:" : "Downloading:") << request.url;

    auto job = QSharedPointer<DownloadBufferJob>(new DownloadBufferJob(networkManager, request),
                                                 &QObject::deleteLater);

    watchConnection(job.get());
    if (startJob(job.get()))
        emit activity();
    return job;
}

QSharedPointer<DownloadFileJob> NetworkManager::runningFileDownload(const QString &localPath)
{
    auto job = fileDownloads.value(localPath).toStrongRef();
    // a failed job isn't handed out, the download starts over
    if (job && !job->hasFailed())
        return job;

    fileDownloads.remove(localPath);
    return {};
}

QSharedPointer<DownloadFileJob> NetworkManager::startFileDownload(DownloadFileJob *newJob)
{
    QPointer<NetworkManager> self(this);
    auto job = QSharedPointer<DownloadFileJob>(newJob,
                                               [self](DownloadFileJob *j)
                                               {
                                                   if (self)
                                                       self->releaseFileDownload(j->filepath);
                                                   j->deleteLater();
                                               });

    fileDownloads.insert(job->filepath, job.toWeakRef());
    watchConnection(newJob);
    if (startJob(newJob, newJob->overwrite || !QFile::exists(newJob->filepath)))
        emit activity();
    return job;
}

QSharedPointer<DownloadFileJob> NetworkManager::downloadAsFile(const QString &url, const QString &localPath,
                                                               const HttpHeaders &headers)
{
    return downloadAsFile(DownloadFileJob::defaultRequest(url, headers), localPath);

}

QSharedPointer<DownloadFileJob> NetworkManager::downloadAsFile(DownloadRequest request, const QString &localPath,
                                                               bool overwrite)
{
    if (auto job = runningFileDownload(localPath))
        return job;

    request.url = fixUrl(request.url);
    qDebug() << "Downloading as file:" << request.url;

    return startFileDownload(new DownloadFileJob(networkManager, request, localPath, overwrite));
}

QSharedPointer<DownloadFileJob> NetworkManager::downloadAsScaledImage(const ImageLink &image,
                                                                      const QString &localPath,
                                                                      const ImageRetries &retries)
{
    if (auto job = runningFileDownload(localPath))
        return job;

    QString urlf = fixUrl(image.url);
    EncryptionDescriptor ed;
    if (!image.xorKey.isEmpty())
    {
        ed.type = XorEncryption;
        ed.key = image.xorKey;
    }
    QString appendUrl = image.appendUrl.isEmpty() ? QString() : fixUrl(image.appendUrl);

    qDebug() << "Downloading as image:" << urlf;

    auto request = DownloadFileJob::defaultRequest(urlf, image.headers);
    request.maxRetries = retries.maxRetries;
    request.retryDelay = retries.retryDelay;
    request.maxRetryDelay = retries.maxRetryDelay;
    auto sjob = new DownloadScaledImageJob(networkManager, imageProcessor, request, localPath, imageRescaleSize,
                                           settings, ed, appendUrl);
    auto job = startFileDownload(sjob);

    // the processed page goes to the reader's cache (before it is saved: the reader can show it meanwhile), the
    // job is kept until it finished (even if the caller drops it)
    auto keepAlive = QSharedPointer<QSharedPointer<DownloadFileJob>>::create(job);
    connect(sjob, &DownloadScaledImageJob::imageReady, this,
            [sjob, this]() { emit downloadedImage(sjob->filepath, sjob->resultImage); });
    connect(sjob, &DownloadJobBase::completed, this, [keepAlive]() { keepAlive->clear(); });
    connect(sjob, &DownloadJobBase::downloadError, this,
            [keepAlive, sjob, url = image.url, this]()
            {
                // the link is fine when the page couldn't be saved, the download was cancelled or not tried
                // (offline)
                bool linkFailed = sjob->error.code != Error::Storage && !sjob->error.isCancelled() &&
                                  sjob->error.code != Error::Offline;
                keepAlive->clear();
                if (linkFailed)
                    emit imageDownloadFailed(url);
            });

    return job;
}

void NetworkManager::setDownloadSettings(const QSize &size, Settings *settings)
{
    imageRescaleSize = size;
    this->settings = settings;
}

void NetworkManager::addCookie(const QString &domain, const QByteArray &name, const QByteArray &value)
{
    QNetworkCookie c(name, value);
    c.setDomain(domain);
    c.setExpirationDate(QDateTime::currentDateTime().addYears(10));

    networkManager->cookieJar()->insertCookie(c);
}

void HeaderRules::add(const QString &domain, const QByteArray &name, const QByteArray &value)
{
    rules.append({domain.toLower(), {name, value}});
}

HttpHeaders HeaderRules::forUrl(const QString &url) const
{
    HttpHeaders headers;
    QString host = QUrl(url).host().toLower();
    for (const auto &rule : rules)
    {
        if (host != rule.domain && !host.endsWith('.' + rule.domain))
            continue;

        bool replaced = false;
        for (auto &header : headers)
            if (header.name.compare(rule.header.name, Qt::CaseInsensitive) == 0)
            {
                header.value = rule.header.value;
                replaced = true;
            }
        if (!replaced)
            headers.append(rule.header);
    }
    return headers;
}

QList<QSslCertificate> NetworkManager::loadCertificates(const QString &certsPath)
{
    // loads the TLS backend
    QSslConfiguration::defaultConfiguration();

    return QSslCertificate::fromPath(certsPath + "/cacert.pem", QSsl::Pem);
}

void NetworkManager::ensureCertificates()
{
    if (certificatesApplied)
        return;
    certificatesApplied = true;

    auto sslConfig = QSslConfiguration::defaultConfiguration();
    sslConfig.setProtocol(QSsl::AnyProtocol);

    QList<QSslCertificate> caCertificates = certificates.result();
    if (caCertificates.size() != 0)
        sslConfig.setCaCertificates(caCertificates);
    else
        qDebug() << "Couldn't load SSL certificates";

    QSslConfiguration::setDefaultConfiguration(sslConfig);
}
