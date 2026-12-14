#include "mainwidget.h"

#include <QWindow>

#include "device.h"

#include "ui_mainwidget.h"
#include "widgetutils.h"

MainWidget::MainWidget(QWidget *parent)
    : QWidget(parent),
      ui(new Ui::MainWidget),
      core(new UltimateMangaReaderCore(this)),
      lastTab(MangaInfoTab),
      virtualKeyboard(new VirtualKeyboard(this)),
      errorMessageWidget(new ErrorMessageWidget(this)),
      powerButtonTimer(new QTimer(this)),
      shown(false),
      sourceUpdatesChecked(false),
      pendingSourceUpdate()
{
    ui->setupUi(this);
    adjustUI();
    ui->batteryIcon->updateIcon();
    setupVirtualKeyboard();

    QObject::connect(powerButtonTimer, &QTimer::timeout, this, &MainWidget::close);

    // Dialogs
    menuDialog = new MenuDialog(this);
    settingsDialog = new SettingsDialog(&core->settings, core->sources, this);
    updateMangaListsDialog = new UpdateMangaListsDialog(core->sources, this);
    clearCacheDialog = new ClearCacheDialog(this);
    wifiDialog = new WifiDialog(this, core->networkManager);
    screensaverDialog = new ScreensaverDialog(this);
    downloadMangaChaptersDialog = new DownloadMangaChaptersDialog(this);
    downloadStatusDialog = new DownloadStatusDialog(this);
    aboutDialog = new AboutDialog(this);
    sourceUpdateDialog = new SourceUpdateDialog(this);
    sourceRepositoryDialog = new SourceRepositoryDialog(this);

    // The hardware keys (power button, sleep cover) go to the open dialog, from where they reach the main
    // widget. An update of the sources that was found while one was open is offered when it is closed.
    for (QDialog *dialog : {static_cast<QDialog *>(updateMangaListsDialog), static_cast<QDialog *>(wifiDialog),
                            static_cast<QDialog *>(downloadMangaChaptersDialog),
                            static_cast<QDialog *>(downloadStatusDialog), static_cast<QDialog *>(menuDialog),
                            static_cast<QDialog *>(settingsDialog), static_cast<QDialog *>(clearCacheDialog),
                            static_cast<QDialog *>(aboutDialog), static_cast<QDialog *>(sourceUpdateDialog),
                            static_cast<QDialog *>(sourceRepositoryDialog), ui->mangaReaderWidget->gotoDialog()})
    {
        dialog->installEventFilter(this);
        QObject::connect(dialog, &QDialog::finished, this,
                         [this]()
                         {
                             if (pendingSourceUpdate)
                                 QTimer::singleShot(0, this, &MainWidget::offerSourceUpdate);
                         });
    }

    QObject::connect(menuDialog, &MenuDialog::finished, this,
                     [this](int b) { menuDialogButtonPressed(static_cast<MenuButton>(b)); });

    // closing it (Cancel, a tap outside) finishes it with 0
    QObject::connect(clearCacheDialog, &ClearCacheDialog::finished, this,
                     [this](int l)
                     {
                         // it is next to the buttons that only clear the cache, and can't be undone
                         if (l == ClearAll)
                         {
                             auto sure = sourceUpdateDialog->ask(
                                 "Clear downloads", "Delete all favorites and the reading progress too?",
                                 "Delete", "Cancel");
                             if (!sure.value_or(false))
                                 return;
                         }
                         if (l >= ClearImages)
                             core->clearDownloadCache(static_cast<ClearDownloadCacheLevel>(l));
                     });

    QObject::connect(updateMangaListsDialog, &UpdateMangaListsDialog::updateClicked, core->mangaListUpdater,
                     &MangaListUpdater::updateMangaLists);

    QObject::connect(downloadMangaChaptersDialog, &DownloadMangaChaptersDialog::downloadConfirmed, this,
                     [this](auto m, auto f, auto t)
                     {
                         if (core->networkManager->isOffline())
                         {
                             showErrorMessage(Error::offline().message);
                             return;
                         }
                         downloadStatusDialog->open();
                         core->mangaChapterDownloadManager->downloadMangaChapters(m, f, t);
                     });

    QObject::connect(downloadStatusDialog, &DownloadStatusDialog::abortDownloads,
                     core->mangaChapterDownloadManager, &MangaChapterDownloadManager::cancelDownloads);

    QObject::connect(downloadStatusDialog, &DownloadStatusDialog::retryFailed, core->mangaChapterDownloadManager,
                     &MangaChapterDownloadManager::retryFailedDownloads);

    // NetworkManager
    updatePageSize();

    QPixmap wifioff(":/images/icons/no-wifi.png");
    QPixmap wifion(":/images/icons/wifi.png");
    wifiIcons[0] = QIcon(
        wifioff.scaledToHeight(SIZES.wifiIconSize * qApp->devicePixelRatio(), Qt::SmoothTransformation));
    wifiIcons[1] =
        QIcon(wifion.scaledToHeight(SIZES.wifiIconSize * qApp->devicePixelRatio(), Qt::SmoothTransformation));

    // emitted on the WiFi thread
    QObject::connect(core->networkManager, &NetworkManager::connectionStatusChanged, this,
                     [this](bool connected)
                     {
                         auto icon = connected ? wifiIcons[1] : wifiIcons[0];
                         ui->toolButtonWifiIcon->setIcon(icon);
                     });

    // the updates of the sources, when the app is online (the first connect)
    QObject::connect(core->networkManager, &NetworkManager::connectionStatusChanged, this,
                     [this](bool connected)
                     {
                         if (connected)
                             checkSourceUpdates();
                     });

    // the favorites on the screen (e.g. after waking up on that tab) are checked once connected, like when the list
    // is shown (not twice: the manager skips the ones it checked a moment ago)
    QObject::connect(core->networkManager, &NetworkManager::wifiConnectFinished, this,
                     [this](bool connected)
                     {
                         if (connected && ui->stackedWidget->currentIndex() == FavoritesTab)
                             core->favoritesManager->updateInfos();
                     });

    // MangaChapterDownloadManager
    QObject::connect(core->mangaChapterDownloadManager, &MangaChapterDownloadManager::error, this,
                     &MainWidget::showErrorMessage);

    QObject::connect(core->mangaChapterDownloadManager, &MangaChapterDownloadManager::downloadStart,
                     downloadStatusDialog, &DownloadStatusDialog::downloadStart);

    QObject::connect(core->mangaChapterDownloadManager,
                     &MangaChapterDownloadManager::downloadPagelistProgress, downloadStatusDialog,
                     &DownloadStatusDialog::downloadPagelistProgress);

    QObject::connect(core->mangaChapterDownloadManager, &MangaChapterDownloadManager::downloadPagesProgress,
                     downloadStatusDialog, &DownloadStatusDialog::downloadPagesProgress);

    QObject::connect(core->mangaChapterDownloadManager, &MangaChapterDownloadManager::downloadImagesProgress,
                     downloadStatusDialog, &DownloadStatusDialog::downloadImagesProgress);

    QObject::connect(core->mangaChapterDownloadManager, &MangaChapterDownloadManager::downloadCompleted,
                     downloadStatusDialog, &DownloadStatusDialog::downloadCompleted);

    // Core
    QObject::connect(core, &UltimateMangaReaderCore::error, this, &MainWidget::showErrorMessage);

    QObject::connect(core, &UltimateMangaReaderCore::timeTick, this, &MainWidget::timerTick);

    QObject::connect(core, &UltimateMangaReaderCore::downloadCacheCleared, this,
                     [this]()
                     {
                         ui->mangaReaderWidget->clearCache();
                         // clearing can remove favorites
                         if (ui->stackedWidget->currentIndex() == FavoritesTab)
                             ui->favoritesWidget->showFavoritesList();
                         if (auto manga = core->mangaController->currentManga)
                             ui->mangaInfoWidget->setFavoriteButtonState(core->favoritesManager->isFavorite(manga));
                     });

    // MangaController
    QObject::connect(core->mangaController, &MangaController::currentMangaChanged, this,
                     [this](auto info)
                     {
                         // the decoded pages of the same manga (opened again, e.g. from favorites) stay valid
                         bool other = ui->mangaInfoWidget->manga() != info;
                         ui->mangaInfoWidget->setManga(info);
                         ui->mangaReaderWidget->setCurrentManga(info);
                         bool state = core->favoritesManager->isFavorite(info);
                         ui->mangaInfoWidget->setFavoriteButtonState(state);
                         setWidgetTab(MangaInfoTab);
                         if (other)
                             ui->mangaReaderWidget->clearCache();
                     });

    QObject::connect(core->mangaController, &MangaController::completedImagePreloadSignal,
                     ui->mangaReaderWidget, &MangaReaderWidget::prefetchImage);

    QObject::connect(core->mangaController, &MangaController::currentIndexChanged, ui->mangaReaderWidget,
                     &MangaReaderWidget::updateCurrentIndex);

    QObject::connect(core->mangaController, &MangaController::currentImageChanged, ui->mangaReaderWidget,
                     &MangaReaderWidget::showImage);

    QObject::connect(core->mangaController, &MangaController::indexMovedOutOfBounds, this,
                     &MainWidget::readerGoBack);

    QObject::connect(core->mangaController, &MangaController::error, this, &MainWidget::showErrorMessage);

    // FavoritesManager
    QObject::connect(core->favoritesManager, &FavoritesManager::error, this, &MainWidget::showErrorMessage);

    // HomeWidget
    ui->homeWidget->setMangaLists(&core->mangaLists);
    ui->homeWidget->setSources(core->sources);
    QObject::connect(ui->homeWidget, &HomeWidget::mangaSourceClicked, core,
                     [this](const QString &sourceId)
                     {
                         core->sources->setCurrent(sourceId);
                         core->activity();
                     });

    QObject::connect(ui->homeWidget, &HomeWidget::mangaClicked, core,
                     &UltimateMangaReaderCore::setCurrentManga);

    QObject::connect(core->mangaListUpdater, &MangaListUpdater::mangaListChanged, ui->homeWidget,
                     &HomeWidget::mangaListChanged);

    // MangaInfoWidget
    QObject::connect(ui->mangaInfoWidget, &MangaInfoWidget::toggleFavoriteClicked, this,
                     [this](auto info)
                     {
                         bool newstate = core->favoritesManager->toggleFavorite(info);
                         ui->mangaInfoWidget->setFavoriteButtonState(newstate);
                     });

    // the index first (it can wait for a page list): the preloads that the reader tab starts are for its neighbours.
    // The info stays on the screen if the reader can't show it (e.g. offline the chapter isn't downloaded).
    QObject::connect(ui->mangaInfoWidget, &MangaInfoWidget::readMangaClicked, this,
                     [this](auto index)
                     {
                         if (core->mangaController->setCurrentIndex(index))
                             setWidgetTab(MangaReaderTab);
                     });

    // the page list of the current chapter might not have loaded when the manga was opened (e.g. offline)
    QObject::connect(ui->mangaInfoWidget, &MangaInfoWidget::readMangaContinueClicked, this,
                     [this]()
                     {
                         if (core->mangaController->showCurrentPage())
                             setWidgetTab(MangaReaderTab);
                     });

    QObject::connect(ui->mangaInfoWidget, &MangaInfoWidget::downloadMangaClicked, this,
                     [this]()
                     {
                         downloadMangaChaptersDialog->show(core->mangaController->currentManga,
                                                           core->mangaController->currentIndex.chapter);
                     });

    // FavoritesWidget
    ui->favoritesWidget->setFavoritesManager(core->favoritesManager);

    QObject::connect(ui->favoritesWidget, &FavoritesWidget::favoriteClicked, this,
                     [this](auto mangainfo, auto jumptoreader)
                     {
                         // the info stays on the screen if the reader can't show it (no chapters)
                         if (core->mangaController->setCurrentManga(mangainfo) && jumptoreader)
                             setWidgetTab(MangaReaderTab);
                     });

    QObject::connect(ui->favoritesWidget, &FavoritesWidget::error, this, &MainWidget::showErrorMessage);


    // MangaReaderWidget
    ui->mangaReaderWidget->setSettings(&core->settings);

    QObject::connect(ui->mangaReaderWidget, &MangaReaderWidget::changeView, this, &MainWidget::setWidgetTab);

    QObject::connect(ui->mangaReaderWidget, &MangaReaderWidget::advancPageClicked, core->mangaController,
                     &MangaController::advanceMangaPage);

    QObject::connect(ui->mangaReaderWidget, &MangaReaderWidget::closeApp, this,
                     &MainWidget::on_pushButtonClose_clicked);

    QObject::connect(ui->mangaReaderWidget, &MangaReaderWidget::back, this, &MainWidget::readerGoBack);

    QObject::connect(ui->mangaReaderWidget, &MangaReaderWidget::frontlightchanged, this,
                     &MainWidget::setFrontLight);

    QObject::connect(ui->mangaReaderWidget, &MangaReaderWidget::gotoIndex, core->mangaController,
                     &MangaController::setCurrentIndex);

    // the other pages (e.g. of chapters downloaded for later) would push the ones the reader needs out
    QObject::connect(core->networkManager, &NetworkManager::downloadedImage, ui->mangaReaderWidget,
                     [this](const QString &path, QSharedPointer<QImage> img)
                     {
                         if (core->mangaController->isNearCurrentPage(path))
                             ui->mangaReaderWidget->addImageToCache(path, img);
                     });

    // SettingsDialog
    QObject::connect(settingsDialog, &SettingsDialog::mangaOrderMethodChanged, core->mangaListUpdater,
                     &MangaListUpdater::sortMangaLists);

    QObject::connect(settingsDialog, &SettingsDialog::ditheringMethodChanged, this,
                     &MainWidget::updateDitheringMode);

    // after the settings dialog is gone
    QObject::connect(settingsDialog, &SettingsDialog::sourcesRepositoryEditRequested, this,
                     &MainWidget::editSourcesRepository, Qt::QueuedConnection);

    // SuspendManager

    QObject::connect(core->suspendManager, &SuspendManager::suspending, this, &MainWidget::onSuspend);
    QObject::connect(core->suspendManager, &SuspendManager::resuming, this, &MainWidget::onResume);
    // a press while going to sleep, whose release only comes after the wake, would close the app right then
    QObject::connect(core->suspendManager, &SuspendManager::enteringSuspend, powerButtonTimer, &QTimer::stop);

    // a source that didn't load would only be missing
    if (!core->sourceLoadErrors.isEmpty())
        QTimer::singleShot(1000, this, [this]() { showErrorMessage(core->sourceLoadErrors.join('\n')); });
}

MainWidget::~MainWidget()
{
    // the widgets and dialogs keep pointers into the core: they go first
    while (auto widget = findChild<QWidget *>(QString(), Qt::FindDirectChildrenOnly))
        delete widget;
    delete core;
    delete ui;
}

void MainWidget::adjustUI()
{
    ui->pushButtonClose->setProperty("type", "borderless");
    ui->pushButtonFavorites->setProperty("type", "borderless");
    ui->pushButtonHome->setProperty("type", "borderless");

    ui->pushButtonClose->setFixedHeight(SIZES.buttonSize);
    ui->pushButtonFavorites->setFixedHeight(SIZES.buttonSize);
    ui->pushButtonHome->setFixedHeight(SIZES.buttonSize);

    ui->toolButtonMenu->setFixedSize(QSize(SIZES.menuIconSize, SIZES.menuIconSize));
    ui->toolButtonMenu->setIconSize(QSize(SIZES.menuIconSize, SIZES.menuIconSize));
    ui->toolButtonWifiIcon->setIconSize(QSize(SIZES.wifiIconSize, SIZES.wifiIconSize));

    ui->labelTitle->setStyleSheet("font-size: 16pt");
}

void MainWidget::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateDitheringMode();

    // not again when the window is restored (desktop), the wakeups resume through the SuspendManager
    if (std::exchange(shown, true))
        return;

    QTimer::singleShot(500, this, &MainWidget::onResume);

    // UMR_OPEN_FAVORITE=<n> opens the n-th favorite in the reader right away, -1 the favorites list (for
    // profiling over ssh, where the screen can't be tapped)
    bool ok = false;
    int favoriteIndex = qEnvironmentVariableIntValue("UMR_OPEN_FAVORITE", &ok);
    if (ok)
        QTimer::singleShot(1500, this,
                           [this, favoriteIndex]()
                           {
                               if (favoriteIndex == -1)
                               {
                                   setWidgetTab(FavoritesTab);
                                   return;
                               }

                               core->favoritesManager->loadInfos();
                               auto info = core->favoritesManager->info(favoriteIndex);
                               if (!info)
                               {
                                   qDebug() << "UMR_OPEN_FAVORITE: no favorite" << favoriteIndex;
                                   return;
                               }
                               core->mangaController->setCurrentManga(info);
                               setWidgetTab(MangaReaderTab);
                           });
}

bool MainWidget::event(QEvent *event)
{
    // e.g. the fractional scale of a Wayland window, which only arrives after it is shown
    if (event->type() == QEvent::DevicePixelRatioChange)
        updatePageSize();

    if (event->type() == QEvent::KeyPress)
        return buttonPressEvent(static_cast<QKeyEvent *>(event));
    else if (event->type() == QEvent::KeyRelease)
        return buttonReleaseEvent(static_cast<QKeyEvent *>(event));
    return QWidget::event(event);
}

bool MainWidget::buttonReleaseEvent(QKeyEvent *event)
{
    if (event->key() == Device::get().powerKey())
    {
        qDebug() << "Powerkey release";
        powerButtonTimer->stop();
        core->suspendManager->powerKeyReleased();

        // handled: through the filter of the home widget it would reach event() too
        return true;
    }
    else if (event->key() == Device::get().sleepCoverKey())
    {
        qDebug() << "Sleepcover opened";
        core->suspendManager->sleepCover(false);

        return true;
    }

    return false;
}

bool MainWidget::buttonPressEvent(QKeyEvent *event)
{
    // the repeats of a held button: the power button's timer must run on, the pages would fly by
    if (event->isAutoRepeat())
        return true;

    if (event->key() == Device::get().powerKey())
    {
        qDebug() << "Powerkey press";
        // held for 2 s it closes the app, not when the press is ignored (e.g. in a bag with the sleep cover closed)
        if (core->suspendManager->powerKeyPressed())
            powerButtonTimer->start(2000);

        return true;
    }
    else if (event->key() == Device::get().sleepCoverKey())
    {
        qDebug() << "Sleepcover closed";
        core->suspendManager->sleepCover(true);

        return true;
    }

    return false;
}

void MainWidget::timerTick()
{
    // low battery guard (not when the level is unknown)
    int batteryLevel = Device::get().batteryLevel();
    if (batteryLevel >= 0 && batteryLevel < 10 && !Device::get().isCharging())
    {
        close();
        return;
    }

    ui->batteryIcon->updateIcon();
    ui->mangaReaderWidget->updateMenuBar();

    // one that was found while something else was shown, after the caller (e.g. onResume) is done
    if (pendingSourceUpdate)
        QTimer::singleShot(0, this, &MainWidget::offerSourceUpdate);
}

void MainWidget::onSuspend()
{
    core->enableTimers(false);
    wifiDialog->cancel();
    screensaverDialog->showRandomScreensaver();
    QTimer::singleShot(0, this, &MainWidget::checkInputBlocked);

    disableFrontLight();

    // the WiFi is switched off after the screensaver is on the screen (SuspendManager), the wait for a running
    // connect would hold it up
}

void MainWidget::onResume()
{
    screensaverDialog->close();
    QTimer::singleShot(0, this, &MainWidget::checkInputBlocked);
    core->enableTimers(true);
    // the low battery guard of the first tick closed the app, the exit would wait for a connect
    if (!isVisible())
        return;

    // in the background, connecting takes seconds when the WiFi was off. The dialog only shows up if it fails.
    wifiDialog->connect();
    // not if it went to sleep again meanwhile
    QTimer::singleShot(200, this,
                       [this]()
                       {
                           if (!core->suspendManager->isSleeping())
                               setupFrontLight();
                       });
}

// Logs a state in which Qt drops the input: a hidden window that is still modal blocks the others (the screensaver,
// when it was opened again in the middle of its close), or the screensaver (a popup, it gets all input) is shown
// while the app is awake.
void MainWidget::checkInputBlocked()
{
    if (auto modal = QGuiApplication::modalWindow(); modal && !modal->isVisible())
        qWarning() << "A hidden modal window blocks the input:" << modal;
    if (screensaverDialog->isVisible() && !core->suspendManager->isSleeping())
        qWarning() << "The screensaver is shown while the app is awake";
}

void MainWidget::setupVirtualKeyboard()
{
    virtualKeyboard->hide();
    ui->verticalLayoutKeyboardContainer->insertWidget(0, virtualKeyboard);

    connect(ui->homeWidget, &HomeWidget::virtualKeyboardRequested, this, &MainWidget::enableVirtualKeyboard);
    // the hardware buttons
    ui->homeWidget->installEventFilter(this);
}

void MainWidget::enableVirtualKeyboard(bool enabled)
{
    if (enabled && Device::get().needsVirtualKeyboard())
        virtualKeyboard->show();
    else
        virtualKeyboard->hide();
}

void MainWidget::disableFrontLight()
{
    Device::get().frontlightOff();
}

void MainWidget::updateDitheringMode()
{
    Device::get().setDithering(core->settings.ditheringMode != NoDithering);
}

void MainWidget::setupFrontLight()
{
    setFrontLight(core->settings.lightValue, core->settings.comflightValue);

    auto frontlight = Device::get().frontlight();
    ui->mangaReaderWidget->setFrontLightPanelState(frontlight.min, frontlight.max, core->settings.lightValue,
                                                   frontlight.naturalMin, frontlight.naturalMax,
                                                   core->settings.comflightValue);
}

void MainWidget::setFrontLight(int light, int comflight)
{
    if (!Device::get().frontlight().available)
        return;

    // the settings keep the slider's value (the device inverts it if its hardware needs that)
    Device::get().setFrontlight(light, comflight);

    if (core->settings.lightValue != light || core->settings.comflightValue != comflight)
    {
        core->settings.lightValue = light;
        core->settings.comflightValue = comflight;

        core->settings.scheduleSerialize();
    }
}

void MainWidget::showErrorMessage(const QString &message)
{
    if (core->settings.hideErrorMessages)
        return;

    errorMessageWidget->showError(message);
    qDebug() << "Error occured:" << message;
}

void MainWidget::on_pushButtonHome_clicked()
{
    setWidgetTab(HomeTab);
}

void MainWidget::on_pushButtonFavorites_clicked()
{
    setWidgetTab(FavoritesTab);
}

void MainWidget::on_pushButtonClose_clicked()
{
    close();
}

void MainWidget::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);

    errorMessageWidget->setFixedWidth(this->width());

    updatePageSize();
}

// The pages are rendered for the screen (in device pixels) when they are downloaded.
void MainWidget::updatePageSize()
{
    setWindowPixelRatio(devicePixelRatioF());

    QSize screen = Device::get().screenSize();
    core->networkManager->setDownloadSettings(screen.isValid() ? screen : this->size() * devicePixelRatioF(),
                                              &core->settings);
}

void MainWidget::setWidgetTab(WidgetTab tab)
{
    enableVirtualKeyboard(false);
    core->mangaController->cancelAllPreloads();

    if (tab == ui->stackedWidget->currentIndex())
        return;
    switch (tab)
    {
        case HomeTab:
            ui->navigationBar->setVisible(true);
            ui->frameHeader->setVisible(true);
            lastTab = HomeTab;
            break;
        case FavoritesTab:
            ui->favoritesWidget->showFavoritesList();
            ui->navigationBar->setVisible(true);
            ui->frameHeader->setVisible(true);
            lastTab = FavoritesTab;
            break;
        case MangaInfoTab:
            ui->navigationBar->setVisible(true);
            ui->frameHeader->setVisible(false);
            lastTab = MangaInfoTab;
            break;
        case MangaReaderTab:
            ui->navigationBar->setVisible(false);
            ui->frameHeader->setVisible(false);
            // the preloads were cancelled above, the neighbours of the page are wanted now
            QTimer::singleShot(50, core->mangaController, &MangaController::preloadNeighbours);
            break;
    }

    ui->batteryIcon->updateIcon();
    ui->stackedWidget->setCurrentIndex(tab);

    // kiwilex issue-15
    // force focus on widget to activate signal for hardware buttons
    QWidget *w = ui->stackedWidget->currentWidget();
    if (w)
        w->setFocus();

    // an update of the sources that was found while reading
    if (pendingSourceUpdate)
        QTimer::singleShot(0, this, &MainWidget::offerSourceUpdate);
}

Task<> MainWidget::checkSourceUpdates(bool reportErrors)
{
    if (std::exchange(sourceUpdatesChecked, true))
        co_return;

    auto repository = core->settings.sourcesRepositoryUrl();
    auto changes = co_await core->sourceUpdater->check(repository);
    // the repository was changed meanwhile, its own check counts
    if (repository != core->settings.sourcesRepositoryUrl())
        co_return;
    if (!changes)
    {
        qDebug() << "Couldn't check for updates of the sources:" << changes.error().message;
        if (reportErrors)
            showErrorMessage("Couldn't read the sources repository: " + changes.error().userMessage());
        // the next connect tries again
        auto code = changes.error().code;
        if (code == Error::Network || code == Error::Timeout || code == Error::Offline)
            sourceUpdatesChecked = false;
        co_return;
    }
    if (changes->isEmpty())
        co_return;

    pendingSourceUpdate = *changes;
    offerSourceUpdate();
}

void MainWidget::editSourcesRepository()
{
    auto repository = sourceRepositoryDialog->ask(core->settings.sourcesRepository, CONF.defaultSourcesRepository);
    if (!repository || *repository == core->settings.sourcesRepository)
        return;
    core->settings.sourcesRepository = *repository;
    core->settings.serialize();

    // the sources of the other repository (now, or at the next connect)
    sourceUpdatesChecked = false;
    pendingSourceUpdate.reset();
    if (core->networkManager->connected)
        checkSourceUpdates(true);
}

void MainWidget::offerSourceUpdate()
{
    if (!pendingSourceUpdate || ui->stackedWidget->currentIndex() == MangaReaderTab ||
        QApplication::activeModalWidget() || QApplication::activePopupWidget())
        return;
    auto changes = *std::exchange(pendingSourceUpdate, std::nullopt);

    // a tap outside is Later
    if (!sourceUpdateDialog->ask("Source updates", changes.summary() + ".\n\nUpdate the sources now?", "Update",
                                 "Later")
             .value_or(false))
        return;

    // the favorites of the removed sources stay (without the source) if the user wants
    QStringList withFavorites;
    int favorites = 0;
    for (const auto &entry : std::as_const(changes.removed))
        if (int count = core->favoritesManager->countOf(entry.id))
        {
            withFavorites.append(entry.name);
            favorites += count;
        }
    bool keepFavorites = true;
    if (favorites > 0)
    {
        auto keep = sourceUpdateDialog->ask(
            "Removed sources",
            QString("%1 %2 removed from the repository. Keep %3 favorite%4 (without the source)?")
                .arg(withFavorites.join(", "), withFavorites.size() == 1 ? "was" : "were")
                .arg(favorites)
                .arg(favorites == 1 ? "" : "s"),
            "Keep", "Remove");
        // a tap outside isn't an answer: the update waits, like with Later
        if (!keep)
            return;
        keepFavorites = *keep;
    }

    sourceUpdateDialog->showBusy("Source updates", "Updating the sources...");
    auto result = core->updateSources(changes, keepFavorites).wait();
    sourceUpdateDialog->finish();
    if (!result)
        showErrorMessage("Couldn't update the sources: " + result.error().userMessage());

    // the favorites of the removed sources can be gone
    if (auto manga = core->mangaController->currentManga)
        ui->mangaInfoWidget->setFavoriteButtonState(core->favoritesManager->isFavorite(manga));
}

void MainWidget::readerGoBack()
{
    setWidgetTab(lastTab);
}

bool MainWidget::eventFilter(QObject *, QEvent *event)
{
    if (event->type() == QEvent::KeyPress)
        return buttonPressEvent(static_cast<QKeyEvent *>(event));
    else if (event->type() == QEvent::KeyRelease)
        return buttonReleaseEvent(static_cast<QKeyEvent *>(event));

    return false;
}

void MainWidget::on_toolButtonMenu_clicked()
{
    menuDialog->move(this->mapToGlobal(QPoint{0, 0}));
    menuDialog->open();
}

void MainWidget::menuDialogButtonPressed(MenuButton button)
{
    switch (button)
    {
        case ExitButton:
            close();
            break;
        case SettingsButton:
            settingsDialog->open();
            break;
        case ClearDownloadsButton:
            clearCacheDialog->open();
            break;
        case UpdateMangaListsButton:
            updateMangaListsDialog->open();
            break;
        case AboutButton:
            aboutDialog->open();
            break;
    }
}

void MainWidget::on_toolButtonWifiIcon_clicked()
{
    // checks the connection in the background, while connected the dialog only shows up if it got lost
    wifiDialog->connect(!core->networkManager->connected);
}
