#pragma once
// MainWindow — єдине вікно GUI-клієнта IdeaBoard (Фронт-2).
//
// ГОЛОВНЕ ПРАВИЛО ПОТОКІВ:
//   * UI-потік — головний потік Qt. Лише він чіпає віджети.
//   * Потік-читач живе всередині ClientCore. Він випромінює сигнали QtClient,
//     а Qt (Qt::AutoConnection → QueuedConnection) кладе виклик слота в чергу
//     подій UI-потоку. Тому слоти onResponse / onEvent / onDisconnected
//     вже виконуються в UI-потоці, і віджети в них змінювати МОЖНА.
//   * connectToServer() і quit() блокують до відповіді сервера, тому їх
//     виконує окремий робочий потік worker_ (щоб вікно не «замерзало»).

#include <QElapsedTimer>
#include <QMainWindow>
#include <QSet>
#include <QString>
#include <QStringList>

#include <functional>
#include <thread>

class QCloseEvent;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTimer;
class QWidget;
class QtClient;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(quint16 defaultPort, const QString& defaultId, QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent* event) override;

private slots:
    // --- від кнопок ---
    void onConnectClicked();
    void onStartClicked();
    void onAddClicked();
    void onProbeClicked();
    void onRawClicked();
    // --- від QtClient (виконуються в UI-потоці, див. вище) ---
    void onConnected(qint64 serverPid, const QString& phase, qint64 remainingMs);
    void onResponse(qint64 id, bool ok, const QString& code, const QStringList& data);
    void onEvent(const QString& type, const QStringList& data);
    void onDisconnected(const QString& reason);
    // --- таймер відліку ---
    void onTick();

private:
    // побудова інтерфейсу
    void buildUi(quint16 defaultPort, const QString& defaultId);

    // робота з мережею
    bool send(const QString& op, const QStringList& args = {});
    void sendVote(const QString& ideaId);
    void sendQueued();
    void startWorker(std::function<void()> job);
    void joinWorker();
    void startConnect();
    void startDisconnect();
    void markDisconnected(const QString& reason);

    // обробка відповідей
    void handleOk(const QString& op, const QStringList& args, const QStringList& data);
    void handleError(const QString& op, const QStringList& args, const QString& code);

    // оновлення вигляду
    void setPhase(const QString& phase, qint64 remainingMs);
    void updateCountdown();
    void updateControls();
    void updateVoteButtons();
    void updateVoteLabel();
    void updateSuggestedId();
    void setConnStatus(const QString& text, bool good);
    void showMessage(const QString& text);
    void log(const QString& line);

    // таблиці
    int findIdeaRow(const QString& ideaId) const;
    void addIdeaRow(const QString& ideaId, const QString& author, const QString& text);
    void showResults(const QStringList& data);
    void resetSession();

    // --- мережа ---
    QtClient* client_ = nullptr;
    std::thread worker_;          // connect / quit, щоб не блокувати UI
    bool busy_ = false;           // worker_ зараз працює
    bool connected_ = false;      // з'єднання встановлено (є відповідь на HELLO)
    QString myId_;                // A / B / C
    QString lastId_;              // з яким ID були підключені востаннє (для збереження стану)

    // --- один незавершений запит (правило протоколу) ---
    qint64 pendingId_ = 0;        // 0 — немає запиту
    QString pendingOp_;
    QStringList pendingArgs_;
    bool resultsWanted_ = false;  // прийшов RESULT_READY, а RESULTS ще не надіслано
    int probeCounter_ = 0;

    // --- стан сеансу ---
    QString phase_ = "—";         // IDLE / IDEAS / VOTING / CLOSED
    qint64 phaseRemainingMs_ = 0; // залишок на момент phaseStamp_
    qint64 phaseTotalMs_ = 0;     // повна тривалість (для прогрес-бара)
    QElapsedTimer phaseStamp_;    // монотонний: коли отримали залишок
    QSet<QString> votedIds_;
    int votesUsed_ = 0;
    QString suggestedId_;

    // --- віджети ---
    QSpinBox* portSpin_ = nullptr;
    QComboBox* idCombo_ = nullptr;
    QPushButton* connectBtn_ = nullptr;
    QLabel* connStatus_ = nullptr;
    QLabel* pidLabel_ = nullptr;
    QLabel* phaseLabel_ = nullptr;
    QLabel* countdownLabel_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QWidget* startPanel_ = nullptr;
    QSpinBox* ideasSecSpin_ = nullptr;
    QSpinBox* voteSecSpin_ = nullptr;
    QPushButton* startBtn_ = nullptr;
    QTableWidget* ideasTable_ = nullptr;
    QLabel* votesLabel_ = nullptr;
    QWidget* addPanel_ = nullptr;
    QLineEdit* idEdit_ = nullptr;
    QLineEdit* textEdit_ = nullptr;
    QPushButton* addBtn_ = nullptr;
    QTableWidget* resultsTable_ = nullptr;
    QPlainTextEdit* logView_ = nullptr;
    QLineEdit* rawEdit_ = nullptr;
    QPushButton* rawBtn_ = nullptr;
    QPushButton* probeBtn_ = nullptr;
    QTimer* tick_ = nullptr;
};
