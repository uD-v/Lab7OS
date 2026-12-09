#include "main_window.h"

#include "qt_client.h"   // обгортка Фронт-1: сигнали замість колбеків

#include <QBrush>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTableWidget>
#include <QTime>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <unistd.h>   // getpid()

namespace {

constexpr int kMaxVotes = 3;

QString phaseTitle(const QString& phase) {
    if (phase == "IDLE") return "Очікування старту";
    if (phase == "IDEAS") return "Фаза 1: додавання ідей";
    if (phase == "VOTING") return "Фаза 2: голосування";
    if (phase == "CLOSED") return "Завершено";
    return "—";
}

// Код помилки сервера → зрозуміле повідомлення. op потрібен, бо один код
// (наприклад CONFLICT) для різних команд означає різне.
QString humanError(const QString& op, const QString& code) {
    if (code == "TIMEOUT")
        return "Сервер не відповів за 10 с — результат операції НЕВІДОМИЙ";
    if (code == "DISCONNECTED") return "З'єднання втрачено — результат операції невідомий";
    if (code == "BAD_REQUEST") return "Некоректний запит (перевірте поля)";
    if (code == "UNKNOWN_OP") return "Невідома команда";
    if (code == "NOT_FOUND") return "Такої ідеї немає";
    if (code == "BAD_STATE") return "Зараз не та фаза для цієї дії";
    if (code == "HELPER_ERROR") return "TallyService недоступний";
    if (code == "BUSY") return "Досягнуто ліміт ідей (20)";
    if (code == "DUPLICATE") {
        if (op == "VOTE") return "Ви вже голосували за цю ідею";
        if (op == "ADD") return "Ідея з таким ID вже існує";
        return "Дублікат";
    }
    if (code == "CONFLICT") {
        if (op == "VOTE") return "Усі 3 голоси вже використано";
        if (op == "START") return "Почати сеанс може лише клієнт A";
        return "Конфлікт";
    }
    return "Помилка " + code;
}

}  // namespace

// ======================================================================
//  Побудова вікна
// ======================================================================

MainWindow::MainWindow(quint16 defaultPort, const QString& defaultId, QWidget* parent)
    : QMainWindow(parent) {
    phaseStamp_.start();   // QElapsedTimer треба запустити до першого elapsed()
    buildUi(defaultPort, defaultId);

    // Таймер відліку: UI лише перемальовує, рішення про фазу ухвалює сервер.
    tick_ = new QTimer(this);
    tick_->setInterval(150);
    connect(tick_, &QTimer::timeout, this, &MainWindow::onTick);
    tick_->start();

    updateControls();
}

MainWindow::~MainWindow() {
    joinWorker();
    if (client_) client_->disconnect(this);   // більше жодних сигналів у знищуване вікно
}

void MainWindow::buildUi(quint16 defaultPort, const QString& defaultId) {
    setWindowTitle("IdeaBoard — клієнт");
    resize(1000, 780);

    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);

    // ---- 1. Панель підключення ----
    auto* connBox = new QGroupBox("Підключення");
    auto* connRow = new QHBoxLayout(connBox);
    portSpin_ = new QSpinBox;
    portSpin_->setRange(1024, 65535);
    portSpin_->setValue(defaultPort);
    idCombo_ = new QComboBox;
    idCombo_->addItems({"A", "B", "C"});
    idCombo_->setCurrentText(defaultId);
    connectBtn_ = new QPushButton("Підключитися");
    connStatus_ = new QLabel;
    connRow->addWidget(new QLabel("Порт:"));
    connRow->addWidget(portSpin_);
    connRow->addWidget(new QLabel("ID:"));
    connRow->addWidget(idCombo_);
    connRow->addWidget(connectBtn_);
    connRow->addStretch();
    connRow->addWidget(connStatus_);
    root->addWidget(connBox);
    setConnStatus("Немає зв'язку", false);

    // ---- 2. PID (для демонстрації T1) ----
    pidLabel_ = new QLabel;
    pidLabel_->setText(QString("Мій PID: %1   |   PID сервера: —").arg(::getpid()));
    root->addWidget(pidLabel_);

    // ---- 3. Фаза, відлік, START ----
    auto* phaseBox = new QGroupBox("Фаза");
    auto* phaseLay = new QVBoxLayout(phaseBox);
    auto* phaseTop = new QHBoxLayout;
    phaseLabel_ = new QLabel("—");
    phaseLabel_->setStyleSheet("font-weight: bold; font-size: 16px;");
    countdownLabel_ = new QLabel("—");
    countdownLabel_->setStyleSheet("font-size: 16px;");
    phaseTop->addWidget(phaseLabel_);
    phaseTop->addStretch();
    phaseTop->addWidget(countdownLabel_);
    phaseLay->addLayout(phaseTop);

    progress_ = new QProgressBar;
    progress_->setRange(0, 1000);
    progress_->setTextVisible(false);
    phaseLay->addWidget(progress_);

    startPanel_ = new QWidget;   // видимий лише для клієнта A
    auto* startRow = new QHBoxLayout(startPanel_);
    startRow->setContentsMargins(0, 0, 0, 0);
    ideasSecSpin_ = new QSpinBox;
    ideasSecSpin_->setRange(5, 60);   // протокол: кожна фаза 5000…60000 мс
    ideasSecSpin_->setValue(20);
    ideasSecSpin_->setSuffix(" с");
    voteSecSpin_ = new QSpinBox;
    voteSecSpin_->setRange(5, 60);
    voteSecSpin_->setValue(20);
    voteSecSpin_->setSuffix(" с");
    startBtn_ = new QPushButton("START");
    startRow->addWidget(new QLabel("Ідеї:"));
    startRow->addWidget(ideasSecSpin_);
    startRow->addWidget(new QLabel("Голосування:"));
    startRow->addWidget(voteSecSpin_);
    startRow->addWidget(startBtn_);
    startRow->addStretch();
    phaseLay->addWidget(startPanel_);
    root->addWidget(phaseBox);

    // ---- 4. Ідеї (ліворуч) і результати (праворуч) ----
    auto* ideasBox = new QGroupBox("Ідеї");
    auto* ideasLay = new QVBoxLayout(ideasBox);
    ideasTable_ = new QTableWidget(0, 4);
    ideasTable_->setHorizontalHeaderLabels({"ID", "Автор", "Текст", ""});
    ideasTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ideasTable_->setSelectionMode(QAbstractItemView::NoSelection);
    ideasTable_->verticalHeader()->hide();
    ideasTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    ideasTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    ideasLay->addWidget(ideasTable_);

    votesLabel_ = new QLabel;
    ideasLay->addWidget(votesLabel_);

    addPanel_ = new QWidget;
    auto* addRow = new QHBoxLayout(addPanel_);
    addRow->setContentsMargins(0, 0, 0, 0);
    idEdit_ = new QLineEdit;
    idEdit_->setMaxLength(3);        // I1…I99
    idEdit_->setFixedWidth(60);
    textEdit_ = new QLineEdit;
    textEdit_->setMaxLength(80);     // ліміт тексту за протоколом
    textEdit_->setPlaceholderText("Текст ідеї (до 80 символів)");
    addBtn_ = new QPushButton("Додати");
    addRow->addWidget(idEdit_);
    addRow->addWidget(textEdit_, 1);
    addRow->addWidget(addBtn_);
    ideasLay->addWidget(addPanel_);

    auto* resultsBox = new QGroupBox("Результати");
    auto* resultsLay = new QVBoxLayout(resultsBox);
    resultsTable_ = new QTableWidget(0, 4);
    resultsTable_->setHorizontalHeaderLabels({"Місце", "ID", "Текст", "Голоси"});
    resultsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    resultsTable_->setSelectionMode(QAbstractItemView::NoSelection);
    resultsTable_->verticalHeader()->hide();
    resultsTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    resultsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    resultsLay->addWidget(resultsTable_);

    auto* split = new QSplitter(Qt::Horizontal);
    split->addWidget(ideasBox);
    split->addWidget(resultsBox);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 2);
    root->addWidget(split, 3);

    // ---- 5. Лог і «сира команда» ----
    auto* logBox = new QGroupBox("Лог (RES і EVT)");
    auto* logLay = new QVBoxLayout(logBox);
    logView_ = new QPlainTextEdit;
    logView_->setReadOnly(true);
    logView_->setMaximumBlockCount(2000);
    logLay->addWidget(logView_);

    auto* rawRow = new QHBoxLayout;
    rawEdit_ = new QLineEdit;
    rawEdit_->setPlaceholderText("Сира команда (T4), напр.  REQ;99;A;FOO");
    rawBtn_ = new QPushButton("Надіслати як є");
    probeBtn_ = new QPushButton("PROBE");
    rawRow->addWidget(rawEdit_, 1);
    rawRow->addWidget(rawBtn_);
    rawRow->addWidget(probeBtn_);
    logLay->addLayout(rawRow);
    root->addWidget(logBox, 2);

    setCentralWidget(central);
    statusBar();   // створити рядок стану

    // ---- Кнопки → слоти (контекст this: виконується в UI-потоці) ----
    connect(connectBtn_, &QPushButton::clicked, this, &MainWindow::onConnectClicked);
    connect(startBtn_, &QPushButton::clicked, this, &MainWindow::onStartClicked);
    connect(addBtn_, &QPushButton::clicked, this, &MainWindow::onAddClicked);
    connect(textEdit_, &QLineEdit::returnPressed, this, &MainWindow::onAddClicked);
    connect(probeBtn_, &QPushButton::clicked, this, &MainWindow::onProbeClicked);
    connect(rawBtn_, &QPushButton::clicked, this, &MainWindow::onRawClicked);
    connect(rawEdit_, &QLineEdit::returnPressed, this, &MainWindow::onRawClicked);

    updateVoteLabel();
}

// ======================================================================
//  Підключення / відключення (у робочому потоці, щоб вікно не замерзало)
// ======================================================================

void MainWindow::startWorker(std::function<void()> job) {
    joinWorker();   // попередній робочий потік уже завершив роботу — join миттєвий
    worker_ = std::thread(std::move(job));
}

void MainWindow::joinWorker() {
    if (worker_.joinable()) worker_.join();
}

void MainWindow::onConnectClicked() {
    if (busy_) return;
    if (connected_) startDisconnect();
    else startConnect();
}

void MainWindow::startConnect() {
    const quint16 port = static_cast<quint16>(portSpin_->value());
    const QString id = idCombo_->currentText();

    // Для кожного підключення — новий QtClient (ядро не розраховане на повторний connect).
    if (client_) {
        client_->disconnect(this);   // старі сигнали більше не потрібні
        client_->deleteLater();
    }
    client_ = new QtClient(this);
    connect(client_, &QtClient::connected, this, &MainWindow::onConnected);
    connect(client_, &QtClient::responseReceived, this, &MainWindow::onResponse);
    connect(client_, &QtClient::eventReceived, this, &MainWindow::onEvent);
    connect(client_, &QtClient::disconnected, this, &MainWindow::onDisconnected);

    busy_ = true;
    setConnStatus("Підключення…", false);
    updateControls();

    QtClient* c = client_;
    startWorker([this, c, port, id] {
        // Цей блок іде в РОБОЧОМУ потоці: connectToServer блокує до відповіді на HELLO.
        QString err;
        const bool ok = c->connectToServer(port, id, &err);
        // Назад в UI-потік — лише через чергу подій.
        QMetaObject::invokeMethod(this, [this, ok, err] {
            busy_ = false;
            if (!ok) {
                setConnStatus("Не вдалося підключитися", false);
                log("✗ Підключення: " + err);
                showMessage("Не вдалося підключитися: " + err);
            }
            updateControls();
        }, Qt::QueuedConnection);
    });
}

void MainWindow::startDisconnect() {
    busy_ = true;
    setConnStatus("Від'єднання…", false);
    updateControls();

    QtClient* c = client_;
    startWorker([this, c] {
        c->quit();   // надсилає QUIT, чекає OK, закриває сокет, join потоку-читача
        QMetaObject::invokeMethod(this, [this] {
            busy_ = false;
            markDisconnected("Від'єднано (QUIT)");
        }, Qt::QueuedConnection);
    });
}

void MainWindow::closeEvent(QCloseEvent* event) {
    // Закриття вікна → QUIT. Тут блокуємо свідомо: процес завершується,
    // і сервер має побачити коректне завершення сеансу.
    joinWorker();
    if (client_) {
        client_->disconnect(this);
        if (client_->isConnected()) client_->quit();
    }
    event->accept();
}

void MainWindow::onConnected(qint64 serverPid, const QString& phase, qint64 remainingMs) {
    // Якщо сервер закрив з'єднання одразу після HELLO — не вважати себе підключеним.
    if (!client_ || !client_->isConnected()) return;

    connected_ = true;
    myId_ = client_->clientId();
    pendingId_ = 0;
    pendingOp_.clear();
    pendingArgs_.clear();

    // Стан зберігаємо при перепідключенні з тим самим ID; з іншим ID — починаємо з нуля.
    if (myId_ != lastId_) resetSession();
    lastId_ = myId_;

    pidLabel_->setText(QString("Мій PID: %1   |   PID сервера: %2   |   Мій ID: %3")
                           .arg(::getpid()).arg(serverPid).arg(myId_));
    setConnStatus("Підключено як " + myId_, true);
    log(QString("✓ HELLO OK: сервер PID %1, фаза %2, залишок %3 мс")
            .arg(serverPid).arg(phase).arg(remainingMs));

    setPhase(phase, remainingMs);
    send("LIST");   // синхронізувати ідеї та фазу (EVT могли прийти раніше за цей слот)
}

void MainWindow::onDisconnected(const QString& reason) {
    markDisconnected("Немає зв'язку: " + reason);
}

void MainWindow::markDisconnected(const QString& reason) {
    // Може викликатися двічі (сигнал від ядра + наше завершення QUIT) — це безпечно.
    connected_ = false;
    pendingId_ = 0;
    pendingOp_.clear();
    pendingArgs_.clear();
    resultsWanted_ = false;
    setConnStatus(reason, false);
    log("✗ " + reason);
    updateControls();   // вимикає дії, вмикає «Підключитися»
}

// ======================================================================
//  Надсилання запитів (лише один незавершений REQ)
// ======================================================================

bool MainWindow::send(const QString& op, const QStringList& args) {
    if (!client_ || !connected_ || pendingId_ != 0) return false;
    QString err;
    const qint64 id = client_->sendRequest(op, args, &err);
    if (id == 0) {
        log("✗ Не надіслано " + op + ": " + err);
        showMessage("Не надіслано: " + err);
        return false;
    }
    // Відповідь прийде сигналом у чергі подій — слот onResponse виконається
    // лише після повернення в цикл подій, тож ці поля встигнуть встановитись.
    pendingId_ = id;
    pendingOp_ = op;
    pendingArgs_ = args;
    log(QString("→ REQ #%1 %2 %3").arg(id).arg(op).arg(args.join(';')));
    updateControls();
    return true;
}

void MainWindow::sendVote(const QString& ideaId) { send("VOTE", {ideaId}); }

void MainWindow::sendQueued() {
    // RESULT_READY міг прийти, поки висів інший запит. Надсилаємо RESULTS щойно можна.
    if (resultsWanted_ && pendingId_ == 0 && connected_) {
        resultsWanted_ = false;
        send("RESULTS");
    }
}

void MainWindow::onStartClicked() {
    send("START", {QString::number(ideasSecSpin_->value() * 1000),
                   QString::number(voteSecSpin_->value() * 1000)});
}

void MainWindow::onAddClicked() {
    const QString id = idEdit_->text().trimmed();
    const QString text = textEdit_->text().trimmed();
    // Локальна перевірка лише для зручності; остаточно все одно перевіряє сервер.
    if (!QRegularExpression("^I([1-9][0-9]?)$").match(id).hasMatch()) {
        showMessage("ID ідеї має вигляд I1…I99");
        return;
    }
    if (text.isEmpty()) {
        showMessage("Введіть текст ідеї");
        return;
    }
    if (text.contains(';') || text.contains(',') || text.contains('|')) {
        showMessage("Текст не повинен містити ; , |");
        return;
    }
    send("ADD", {id, text});
}

void MainWindow::onProbeClicked() {
    send("PROBE", {QString("gui-%1-%2").arg(myId_).arg(++probeCounter_)});
}

void MainWindow::onRawClicked() {
    const QString line = rawEdit_->text();
    if (line.isEmpty() || !client_) return;
    QString err;
    if (client_->sendRaw(line, &err)) log("→ RAW " + line);   // відповідь прийде в onResponse
    else log("✗ RAW не надіслано: " + err);
}

// ======================================================================
//  Відповіді (RES) і події (EVT)
// ======================================================================

void MainWindow::onResponse(qint64 id, bool ok, const QString& code, const QStringList& data) {
    const QString verdict = ok ? QString("OK") : QString("ERR " + code);
    log(QString("← RES #%1 %2 %3").arg(id).arg(verdict).arg(data.join(';')));

    // Чужа відповідь (на «сиру команду» або запізніла після тайм-ауту) — лише в лог.
    if (pendingId_ == 0 || id != pendingId_) return;

    const QString op = pendingOp_;
    const QStringList args = pendingArgs_;
    pendingId_ = 0;
    pendingOp_.clear();
    pendingArgs_.clear();

    if (ok) handleOk(op, args, data);
    else handleError(op, args, code);

    sendQueued();
    updateControls();
}

void MainWindow::handleOk(const QString& op, const QStringList& args, const QStringList& data) {
    if (op == "START") {
        showMessage("Сеанс запущено");   // фаза прийде подією EVT;PHASE;IDEAS
    } else if (op == "ADD") {
        // Автору EVT;IDEA не надсилається («іншим»), тому додаємо свій рядок самі.
        idEdit_->clear();
        textEdit_->clear();
        addIdeaRow(args.value(0), myId_, args.value(1));
        showMessage("Ідею додано");
    } else if (op == "VOTE") {
        votedIds_.insert(args.value(0));
        votesUsed_ = data.value(0).section('/', 0, 0).toInt();   // «2/3» → 2
        updateVoteLabel();
        showMessage("Голос зараховано");
    } else if (op == "LIST") {
        // data: фаза ; залишок_мс ; "I1|A|текст,I2|B|текст"
        setPhase(data.value(0), data.value(1).toLongLong());
        ideasTable_->setRowCount(0);
        const QStringList items = data.value(2).split(',', Qt::SkipEmptyParts);
        for (const QString& item : items) {
            const QStringList p = item.split('|');
            if (p.size() == 3) addIdeaRow(p[0], p[1], p[2]);
        }
    } else if (op == "RESULTS") {
        showResults(data);
        showMessage("Рейтинг отримано");
    } else if (op == "PROBE") {
        const bool same = (data.value(0) == args.value(0));
        showMessage(same ? "PROBE: токен збігається" : "PROBE: токен НЕ збігається!");
    }
}

void MainWindow::handleError(const QString& op, const QStringList& args, const QString& code) {
    if (op == "VOTE" && code == "DUPLICATE") votedIds_.insert(args.value(0));  // уже голосували
    if (op == "VOTE" && code == "CONFLICT") votesUsed_ = kMaxVotes;            // ліміт вичерпано
    updateVoteLabel();

    const QString msg = humanError(op, code);
    log(QString("✗ %1: %2").arg(op).arg(msg));
    showMessage(msg);
}

void MainWindow::onEvent(const QString& type, const QStringList& data) {
    log(QString("⇐ EVT %1 %2").arg(type).arg(data.join(';')));

    if (type == "PHASE") {
        const QString newPhase = data.value(0);
        // Новий сеанс починається входом у IDEAS — старі ідеї, голоси й рейтинг скидаємо.
        if (newPhase == "IDEAS" && phase_ != "IDEAS") resetSession();
        setPhase(newPhase, data.value(1).toLongLong());
    } else if (type == "IDEA") {
        addIdeaRow(data.value(0), data.value(1), data.value(2));
    } else if (type == "RESULT_READY") {
        // Рейтинг запитуємо автоматично, без дій користувача. Якщо зараз висить
        // інший запит — запам'ятовуємо й надішлемо після відповіді.
        resultsWanted_ = true;
        sendQueued();
        updateControls();
    }
}

// ======================================================================
//  Фаза та відлік
// ======================================================================

void MainWindow::setPhase(const QString& phase, qint64 remainingMs) {
    const bool changed = (phase != phase_);
    phase_ = phase;
    phaseRemainingMs_ = remainingMs;
    phaseStamp_.restart();   // момент отримання залишку — монотонний годинник
    if (changed || remainingMs > phaseTotalMs_) phaseTotalMs_ = remainingMs;
    phaseLabel_->setText(phaseTitle(phase));
    updateCountdown();
    updateControls();
}

void MainWindow::onTick() { updateCountdown(); }

void MainWindow::updateCountdown() {
    const bool running = (phase_ == "IDEAS" || phase_ == "VOTING");
    if (!running) {
        countdownLabel_->setText("—");
        progress_->setValue(phase_ == "CLOSED" ? 1000 : 0);
        return;
    }
    // Залишок = отриманий від сервера залишок − час, що минув локально.
    const qint64 left = std::max<qint64>(0, phaseRemainingMs_ - phaseStamp_.elapsed());
    if (left == 0) countdownLabel_->setText("очікування сервера…");
    else countdownLabel_->setText(QString::number(left / 1000.0, 'f', 1) + " с");

    int value = 0;
    if (phaseTotalMs_ > 0) value = static_cast<int>(1000 - left * 1000 / phaseTotalMs_);
    progress_->setValue(std::clamp(value, 0, 1000));
}

// ======================================================================
//  Стан кнопок
// ======================================================================

void MainWindow::updateControls() {
    const bool idle = connected_ && pendingId_ == 0;   // можна надсилати новий запит

    connectBtn_->setText(connected_ ? "Від'єднатися" : "Підключитися");
    connectBtn_->setEnabled(!busy_);
    portSpin_->setEnabled(!connected_ && !busy_);
    idCombo_->setEnabled(!connected_ && !busy_);

    startPanel_->setVisible(connected_ && myId_ == "A");
    startPanel_->setEnabled(idle && phase_ == "IDLE");

    addPanel_->setEnabled(idle && phase_ == "IDEAS");
    rawEdit_->setEnabled(connected_);
    rawBtn_->setEnabled(connected_);
    probeBtn_->setEnabled(idle);

    updateVoteButtons();
    // Це лише зручність: сервер усе одно перевіряє фазу й ліміти сам.
}

void MainWindow::updateVoteButtons() {
    const bool canVote = connected_ && pendingId_ == 0 && phase_ == "VOTING" &&
                         votesUsed_ < kMaxVotes;
    for (int r = 0; r < ideasTable_->rowCount(); ++r) {
        auto* btn = qobject_cast<QPushButton*>(ideasTable_->cellWidget(r, 3));
        if (!btn) continue;
        const bool voted = votedIds_.contains(ideasTable_->item(r, 0)->text());
        btn->setText(voted ? "✓ Ви проголосували" : "Голосувати");
        btn->setEnabled(canVote && !voted);
    }
}

void MainWindow::updateVoteLabel() {
    votesLabel_->setText(QString("Використано голосів: %1/%2").arg(votesUsed_).arg(kMaxVotes));
}

void MainWindow::setConnStatus(const QString& text, bool good) {
    connStatus_->setText(text);
    connStatus_->setStyleSheet(good ? "color: #1b8a3a; font-weight: bold;"
                                    : "color: #b3261e; font-weight: bold;");
}

void MainWindow::showMessage(const QString& text) { statusBar()->showMessage(text, 8000); }

void MainWindow::log(const QString& line) {
    logView_->appendPlainText(QTime::currentTime().toString("HH:mm:ss.zzz") + "  " + line);
}

// ======================================================================
//  Таблиці
// ======================================================================

int MainWindow::findIdeaRow(const QString& ideaId) const {
    for (int r = 0; r < ideasTable_->rowCount(); ++r)
        if (ideasTable_->item(r, 0)->text() == ideaId) return r;
    return -1;
}

void MainWindow::addIdeaRow(const QString& ideaId, const QString& author, const QString& text) {
    if (ideaId.isEmpty() || findIdeaRow(ideaId) >= 0) return;   // не дублювати рядки

    const int r = ideasTable_->rowCount();
    ideasTable_->insertRow(r);
    ideasTable_->setItem(r, 0, new QTableWidgetItem(ideaId));
    ideasTable_->setItem(r, 1, new QTableWidgetItem(author));
    ideasTable_->setItem(r, 2, new QTableWidgetItem(text));

    auto* btn = new QPushButton("Голосувати");
    connect(btn, &QPushButton::clicked, this, [this, ideaId] { sendVote(ideaId); });
    ideasTable_->setCellWidget(r, 3, btn);

    updateSuggestedId();
    updateVoteButtons();
}

void MainWindow::updateSuggestedId() {
    QString next;
    for (int n = 1; n <= 99; ++n) {
        const QString candidate = "I" + QString::number(n);
        if (findIdeaRow(candidate) < 0) { next = candidate; break; }
    }
    // Підставляємо, лише якщо користувач сам нічого не вводив.
    if (idEdit_->text().isEmpty() || idEdit_->text() == suggestedId_) idEdit_->setText(next);
    suggestedId_ = next;
}

void MainWindow::showResults(const QStringList& data) {
    // data: "I3=3,I4=2,I1=1,I2=1" ; "I3,I4,I1" (рейтинг; топ-3)
    resultsTable_->setRowCount(0);
    const QStringList ranking = data.value(0).split(',', Qt::SkipEmptyParts);
    const QStringList top3 = data.value(1).split(',', Qt::SkipEmptyParts);

    int place = 0;
    for (const QString& entry : ranking) {
        const QStringList kv = entry.split('=');
        if (kv.size() != 2) continue;
        ++place;
        const int row = resultsTable_->rowCount();
        resultsTable_->insertRow(row);

        const int ideaRow = findIdeaRow(kv[0]);
        const QString text = ideaRow >= 0 ? ideasTable_->item(ideaRow, 2)->text() : QString();
        const bool highlight = top3.contains(kv[0]);

        const QStringList cells = {QString::number(place), kv[0], text, kv[1]};
        for (int col = 0; col < cells.size(); ++col) {
            auto* item = new QTableWidgetItem(cells[col]);
            if (highlight) {   // топ-3: явно задаємо і фон, і колір тексту
                item->setBackground(QBrush(QColor(255, 224, 130)));
                item->setForeground(QBrush(Qt::black));
            }
            resultsTable_->setItem(row, col, item);
        }
    }
}

void MainWindow::resetSession() {
    ideasTable_->setRowCount(0);
    resultsTable_->setRowCount(0);
    votedIds_.clear();
    votesUsed_ = 0;
    updateVoteLabel();
    updateSuggestedId();
}
