// Copyright 2017-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the misc/licenses/gplv2.txt file included.

#include <QComboBox>
#include <QFuture>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QString>
#include <QtConcurrent/QtConcurrentRun>
#include "citra_qt/citra_qt.h"
#include "citra_qt/multiplayer/direct_connect.h"
#include "citra_qt/multiplayer/message.h"
#include "citra_qt/multiplayer/room_history.h"
#include "citra_qt/multiplayer/validation.h"
#include "citra_qt/uisettings.h"
#include "core/hle/service/cfg/cfg.h"
#include "network/network.h"
#include "ui_direct_connect.h"

enum class ConnectionType : u8 { TraversalServer, IP };

DirectConnectWindow::DirectConnectWindow(Core::System& system_, QWidget* parent)
    : QDialog(parent, Qt::WindowTitleHint | Qt::WindowCloseButtonHint | Qt::WindowSystemMenuHint),
      ui(std::make_unique<Ui::DirectConnect>()), system{system_} {

    ui->setupUi(this);

    // setup the watcher for background connections
    watcher = new QFutureWatcher<void>;
    connect(watcher, &QFutureWatcher<void>::finished, this, &DirectConnectWindow::OnConnection);

    ui->nickname->setReadOnly(true);
    ui->ip->setValidator(validation.GetIP());
    ui->ip->setText(UISettings::values.ip);
    ui->port->setValidator(validation.GetPort());
    ui->port->setText(UISettings::values.port);

    // Recently joined rooms: picking one fills the address and port
    auto* history_layout = new QHBoxLayout;
    history_label = new QLabel(tr("Recent rooms"), this);
    history_combo = new QComboBox(this);
    history_combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    clear_history_button = new QPushButton(tr("Clear history"), this);
    history_layout->addWidget(history_label);
    history_layout->addWidget(history_combo, 1);
    history_layout->addWidget(clear_history_button);
    ui->verticalLayout_2->insertLayout(0, history_layout);
    connect(history_combo, qOverload<int>(&QComboBox::activated), this,
            &DirectConnectWindow::OnHistorySelected);
    connect(clear_history_button, &QPushButton::clicked, this, [this] {
        RoomHistory::Clear();
        PopulateHistory();
    });
    PopulateHistory();

    // TODO(jroweboy): Show or hide the connection options based on the current value of the combo
    // box. Add this back in when the traversal server support is added.
    connect(ui->connect, &QPushButton::clicked, this, &DirectConnectWindow::Connect);
}

DirectConnectWindow::~DirectConnectWindow() = default;

void DirectConnectWindow::RetranslateUi() {
    ui->retranslateUi(this);
    history_label->setText(tr("Recent rooms"));
    clear_history_button->setText(tr("Clear history"));
    PopulateHistory();
}

void DirectConnectWindow::showEvent(QShowEvent* event) {
    ui->nickname->setText(QString::fromStdString(Service::CFG::GetUsername(system)));
    PopulateHistory();
    QDialog::showEvent(event);
}

void DirectConnectWindow::PopulateHistory() {
    const auto entries = RoomHistory::Load();
    history_combo->clear();
    history_combo->addItem(tr("(select a room)"));
    for (const auto& entry : entries) {
        const QString name = entry.name.isEmpty() ? tr("(no name)") : entry.name;
        history_combo->addItem(QStringLiteral("%1  (%2:%3)").arg(name, entry.ip, entry.port));
    }
    history_combo->setEnabled(!entries.empty());
    clear_history_button->setEnabled(!entries.empty());
}

void DirectConnectWindow::OnHistorySelected(int index) {
    const auto entries = RoomHistory::Load();
    if (index <= 0 || index > static_cast<int>(entries.size())) {
        return;
    }
    const auto& entry = entries[index - 1];
    ui->ip->setText(entry.ip);
    ui->port->setText(entry.port);
}

void DirectConnectWindow::Connect() {

    int pos = 0;
    QString nickname = ui->nickname->text();
    if (validation.GetNickname()->validate(nickname, pos) != QValidator::Acceptable) {
        NetworkMessage::ErrorManager::ShowError(NetworkMessage::ErrorManager::USERNAME_NOT_VALID);
        return;
    }
    if (const auto member = Network::GetRoomMember().lock()) {
        // Prevent the user from trying to join a room while they are already joining.
        if (member->GetState() == Network::RoomMember::State::Joining) {
            return;
        } else if (member->IsConnected()) {
            // And ask if they want to leave the room if they are already in one.
            if (!NetworkMessage::WarnDisconnect()) {
                return;
            }
        }
    }
    if (!ui->ip->hasAcceptableInput()) {
        NetworkMessage::ErrorManager::ShowError(NetworkMessage::ErrorManager::IP_ADDRESS_NOT_VALID);
        return;
    }
    if (!ui->port->hasAcceptableInput()) {
        NetworkMessage::ErrorManager::ShowError(NetworkMessage::ErrorManager::PORT_NOT_VALID);
        return;
    }

    // Store settings
    UISettings::values.ip = ui->ip->text();
    UISettings::values.port =
        !ui->port->text().isEmpty() ? ui->port->text() : UISettings::values.port;

    // Add this room to the history once the join succeeds (see MultiplayerState)
    UISettings::values.record_room_history_on_join = true;
    UISettings::values.pending_room_ip = ui->ip->text();
    UISettings::values.pending_room_port = UISettings::values.port;
    UISettings::values.pending_room_password = ui->password->text();

    // attempt to connect in a different thread
    QFuture<void> f = QtConcurrent::run([&] {
        if (auto room_member = Network::GetRoomMember().lock()) {
            auto port = UISettings::values.port.toUInt();
            room_member->Join(ui->nickname->text().toStdString(),
                              Service::CFG::GetConsoleIdHash(system),
                              ui->ip->text().toStdString().c_str(), port, 0,
                              Service::CFG::GetConsoleMacAddress(system),
                              ui->password->text().toStdString().c_str());
        }
    });
    watcher->setFuture(f);
    // and disable widgets and display a connecting while we wait
    BeginConnecting();
}

void DirectConnectWindow::BeginConnecting() {
    ui->connect->setEnabled(false);
    ui->connect->setText(tr("Connecting"));
}

void DirectConnectWindow::EndConnecting() {
    ui->connect->setEnabled(true);
    ui->connect->setText(tr("Connect"));
}

void DirectConnectWindow::OnConnection() {
    EndConnecting();

    if (auto room_member = Network::GetRoomMember().lock()) {
        if (room_member->GetState() == Network::RoomMember::State::Joined ||
            room_member->GetState() == Network::RoomMember::State::Moderator) {

            close();
        }
    }
}
