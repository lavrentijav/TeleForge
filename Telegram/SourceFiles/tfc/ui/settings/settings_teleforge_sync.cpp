// Copyright @Radolyn, 2026
#include "tfc/ui/settings/settings_teleforge_sync.h"

#include "lang_auto.h"

#include "tfc/features/sync/teleforge_bootstrap_config.h"
#include "tfc/features/sync/teleforge_bootstrap_crypto.h"
#include "tfc/features/sync/teleforge_sync.h"
#include "tfc/features/sync/teleforge_sync_watch.h"
#include "tfc/ui/teleforge_upload_bar.h"
#include "tfc/features/sync/teleforge_sync_mysql.h"
#include "tfc/features/sync/teleforge_sync_pg.h"
#include "tfc/features/teleforge/teleforge_core.h"
#include "tfc/features/teleforge/teleforge_storage.h"
#include "tfc/ui/settings/tf_builder.h"
#include "tfc/ui/settings/settings_tf_utils.h"
#include "tfc/ui/settings/settings_main.h"
#include "core/application.h"
#include "core/file_utilities.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"
#include "ui/boxes/confirm_box.h"
#include "ui/rp_widget.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"

#include <rpl/combine.h>
#include <rpl/map.h>
#include <rpl/rpl.h>
#include <rpl/variable.h>

#include <algorithm>
#include <memory>

#include <QtGui/QPainter>

#include <QtCore/QDateTime>
#include <QtCore/QFile>
#include <QtCore/QPointer>
#include <QtCore/QSaveFile>
#include <QtCore/QRegularExpression>
#include <QtCore/QStringList>

namespace Settings {

using namespace Builder;
using namespace AyBuilder;

namespace {

struct ParsedConn {
	QString host;
	QString port;
	QString db;
	QString user;
	QString password;
};

[[nodiscard]] ParsedConn ParseConnString(const QString &s) {
	auto r = ParsedConn();
	const auto tokens = s.split(
		QRegularExpression(u"[\\s;]+"_q),
		Qt::SkipEmptyParts);
	for (const auto &t : tokens) {
		const auto eq = t.indexOf('=');
		if (eq <= 0) {
			continue;
		}
		const auto k = t.left(eq).trimmed().toLower();
		const auto v = t.mid(eq + 1).trimmed();
		if (k == u"host"_q || k == u"server"_q) {
			r.host = v;
		} else if (k == u"port"_q) {
			r.port = v;
		} else if (k == u"dbname"_q || k == u"db"_q || k == u"database"_q) {
			r.db = v;
		} else if (k == u"user"_q || k == u"uid"_q) {
			r.user = v;
		} else if (k == u"password"_q || k == u"pwd"_q) {
			r.password = v;
		}
	}
	return r;
}

[[nodiscard]] QString ComposeConnString(const ParsedConn &p) {
	auto parts = QStringList();
	if (!p.host.isEmpty()) {
		parts << u"host="_q + p.host;
	}
	if (!p.port.isEmpty()) {
		parts << u"port="_q + p.port;
	}
	if (!p.db.isEmpty()) {
		parts << u"dbname="_q + p.db;
	}
	if (!p.user.isEmpty()) {
		parts << u"user="_q + p.user;
	}
	if (!p.password.isEmpty()) {
		parts << u"password="_q + p.password;
	}
	return parts.join(' ');
}

void ShowPickMenu(
		QWidget *parent,
		QPoint globalPos,
		const QStringList &items,
		Fn<void(const QString &)> onPick) {
	if (!parent || items.isEmpty()) {
		return;
	}
	const auto menu = Ui::CreateChild<Ui::PopupMenu>(parent, st::defaultPopupMenu);
	for (const auto &s : items) {
		menu->addAction(s, [=] {
			onPick(s);
			menu->hideMenu();
		});
	}
	menu->deleteOnHide(true);
	menu->popup(globalPos);
}

const auto kMeta = BuildHelper({
	.id = TeleForgeSync::Id(),
	.parentId = TfMain::Id(),
	.title = &tr::tf_CategoryTeleForgeSync,
	.icon = &st::menuIconDownload,
}, [](SectionBuilder &builder) {
	auto ayu = TfSectionBuilder(builder);
	const auto controller = builder.controller();
	const auto syncEnabled = std::make_shared<rpl::variable<bool>>(
		TeleForge::LoadPersonalityCore().value_or(
			TeleForge::DefaultPersonalityCore()).memorySyncEnabled);

	builder.addSkip();
	builder.addSubsectionTitle(tr::tf_SyncDevicesSection());

	ayu.addToggle({
		.id = u"teleforge/memorySync"_q,
		.title = tr::tf_SyncViaTelegram(),
		.getter = [=] {
			return TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore()).memorySyncEnabled;
		},
		.setter = [=](bool v) {
			auto p = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			p.memorySyncEnabled = v;
			p.updatedAt = QDateTime::currentDateTimeUtc();
			TeleForge::PersistPersonalityCore(p);
			*syncEnabled = v;
			TeleForge::Sync::RestartWatcher(&controller->session());
			if (v) {
				TeleForge::Sync::ensureSyncChat(
					&controller->session(),
					[=](bool ok, QString message) {
						controller->showToast(message);
					});
			}
		},
	});
	builder.addDividerText(tr::tf_SyncEnableHint());

	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto c = wctx.container;
			const auto syncNow = c->add(
				object_ptr<Ui::SettingsButton>(
					c,
					tr::tf_SyncNow(),
					st::settingsButtonNoIcon));
			syncNow->setClickedCallback([=] {
				TeleForge::Sync::syncNow(&controller->session(), [=](QString msg) {
					controller->showToast(msg);
				});
			});
		}, [](const SearchContext &) {});
	});

	builder.addSkip();
	builder.addSubsectionTitle(tr::tf_SyncCloudSection());

	builder.add([&](const BuildContext &ctx) {
		v::match(ctx, [&](const WidgetContext &wctx) {
			const auto c = wctx.container;
			const auto core = TeleForge::LoadPersonalityCore().value_or(
				TeleForge::DefaultPersonalityCore());
			const auto parsed = ParseConnString(core.pgConnString);

			// Reactive provider state — holds the cloudBackend value
			// (0 = Telegram, 1 = PostgreSQL, 2 = MySQL).
			const auto provider = c->lifetime().make_state<rpl::variable<int>>(
				core.cloudBackend);
			const auto backendName = [](int b) {
				return (b == 1)
					? u"PostgreSQL"_q
					: (b == 2)
					? u"MySQL / MariaDB"_q
					: tr::tf_SyncBackendTelegram(tr::now);
			};

			// --- Provider selector (Telegram / MySQL / PostgreSQL) ---
			const auto providerBtn = c->add(object_ptr<Ui::SettingsButton>(
				c,
				provider->value() | rpl::map([=](int b) {
					return tr::tf_SyncProvider(
						tr::now,
						lt_backend,
						backendName(b));
				}),
				st::settingsButtonNoIcon));
			providerBtn->setClickedCallback([=] {
				ShowPickMenu(
					providerBtn,
					providerBtn->mapToGlobal(
						QPoint(0, providerBtn->height())),
					{
						tr::tf_SyncBackendTelegram(tr::now),
						u"MySQL / MariaDB"_q,
						u"PostgreSQL"_q,
					},
					[=](const QString &choice) {
						const auto value = choice.startsWith(u"PostgreSQL"_q)
							? 1
							: choice.startsWith(u"MySQL"_q)
							? 2
							: 0;
						*provider = value;
						auto p = TeleForge::LoadPersonalityCore().value_or(
							TeleForge::DefaultPersonalityCore());
						p.cloudBackend = value;
						p.updatedAt = QDateTime::currentDateTimeUtc();
						TeleForge::PersistPersonalityCore(p);
					});
			});

			AddSettingsHint(c, rpl::combine(
				provider->value(),
				syncEnabled->value()) | rpl::map([](int backend, bool enabled) {
				if (!enabled) {
					return tr::tf_SyncStatusDisabled(tr::now);
				}
#ifndef TELEFORGE_WITH_POSTGRES
				if (backend == 1) {
					return tr::tf_SyncStatusUnsupported(tr::now);
				}
#endif // TELEFORGE_WITH_POSTGRES
#ifndef TELEFORGE_WITH_MYSQL
				if (backend == 2) {
					return tr::tf_SyncStatusUnsupported(tr::now);
				}
#endif // TELEFORGE_WITH_MYSQL
				return tr::tf_SyncStatusEnabled(tr::now);
			}));

			// --- PostgreSQL version (shown only for PostgreSQL) ---
			const auto versionWrap = c->add(
				object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
					c,
					object_ptr<Ui::VerticalLayout>(c)));
			const auto versionInner = versionWrap->entity();
			const auto pgVersion = c->lifetime()
				.make_state<rpl::variable<QString>>(
					core.pgVersion.isEmpty() ? u"18"_q : core.pgVersion);
			const auto versionBtn = versionInner->add(
				object_ptr<Ui::SettingsButton>(
					versionInner,
					pgVersion->value() | rpl::map([](const QString &v) {
						return tr::tf_SyncPgVersion(
							tr::now,
							lt_version,
							v);
					}),
					st::settingsButtonNoIcon));
			versionBtn->setClickedCallback([=] {
				ShowPickMenu(
					versionBtn,
					versionBtn->mapToGlobal(QPoint(0, versionBtn->height())),
					{ u"18"_q, u"17"_q, u"16"_q, u"15"_q, u"14"_q, u"13"_q },
					[=](const QString &choice) {
						*pgVersion = choice;
						auto p = TeleForge::LoadPersonalityCore().value_or(
							TeleForge::DefaultPersonalityCore());
						p.pgVersion = choice;
						p.updatedAt = QDateTime::currentDateTimeUtc();
						TeleForge::PersistPersonalityCore(p);
					});
			});
			versionWrap->toggleOn(provider->value() | rpl::map([](int b) {
				return b == 1;
			}));
			versionWrap->finishAnimating();

			// --- Connection fields (shown for any DB backend) ---
			const auto connWrap = c->add(
				object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
					c,
					object_ptr<Ui::VerticalLayout>(c)));
			const auto inner = connWrap->entity();

			// host : port on a single row (two inputs split by a colon).
			const auto row = inner->add(
				object_ptr<Ui::RpWidget>(inner),
				st::boxRowPadding);
			const auto host = Ui::CreateChild<Ui::InputField>(
				row,
				st::defaultInputField,
				Ui::InputField::Mode::SingleLine,
				rpl::single(tr::tf_SyncHostPlaceholder(tr::now)),
				TextWithTags{ parsed.host });
			const auto colon = Ui::CreateChild<Ui::FlatLabel>(
				row,
				rpl::single(u":"_q),
				st::defaultFlatLabel);
			const auto port = Ui::CreateChild<Ui::InputField>(
				row,
				st::defaultInputField,
				Ui::InputField::Mode::SingleLine,
				rpl::single(tr::tf_SyncPortPlaceholder(tr::now)),
				TextWithTags{ parsed.port });
			rpl::combine(
				row->widthValue(),
				host->heightValue()
			) | rpl::on_next([=](int w, int h) {
				constexpr auto kColonSlot = 12;
				constexpr auto kGap = 8;
				const auto portW = std::clamp(w / 4, 56, 110);
				const auto hostW = std::max(
					0,
					w - portW - kColonSlot - 2 * kGap);
				host->setGeometry(0, 0, hostW, h);
				colon->moveToLeft(
					hostW + kGap + (kColonSlot - colon->width()) / 2,
					(h - colon->height()) / 2);
				port->setGeometry(
					hostW + kGap + kColonSlot + kGap,
					0,
					portW,
					h);
				row->resize(w, h);
			}, row->lifetime());

			const auto db = inner->add(
				object_ptr<Ui::InputField>(
					inner,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(tr::tf_SyncDatabasePlaceholder(tr::now)),
					TextWithTags{ parsed.db }),
				st::boxRowPadding);
			const auto user = inner->add(
				object_ptr<Ui::InputField>(
					inner,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(tr::tf_SyncUserPlaceholder(tr::now)),
					TextWithTags{ parsed.user }),
				st::boxRowPadding);
			const auto addPassword = [=](QString placeholder, QString value) {
				auto wrap = object_ptr<Ui::RpWidget>(inner);
				const auto raw = wrap.data();
				const auto field = Ui::CreateChild<Ui::PasswordInput>(
					raw,
					st::defaultInputField,
					rpl::single(std::move(placeholder)),
					value);
				field->heightValue() | rpl::on_next([=](int height) {
					raw->resize(raw->width(), height);
				}, field->lifetime());
				raw->widthValue() | rpl::on_next([=](int width) {
					field->resize(width, field->height());
				}, field->lifetime());
				inner->add(std::move(wrap), st::boxRowPadding);
				return field;
			};
			const auto password = addPassword(
				tr::tf_SyncPasswordPlaceholder(tr::now),
				parsed.password);

			const auto collect = [=] {
				return ParsedConn{
					.host = host->getLastText().trimmed(),
					.port = port->getLastText().trimmed(),
					.db = db->getLastText().trimmed(),
					.user = user->getLastText().trimmed(),
					.password = password->getLastText().trimmed(),
				};
			};

			const auto save = inner->add(object_ptr<Ui::SettingsButton>(
				inner,
				tr::tf_SyncSaveConnection(),
				st::settingsButtonNoIcon));
			save->setClickedCallback([=] {
				auto p = TeleForge::LoadPersonalityCore().value_or(
					TeleForge::DefaultPersonalityCore());
				p.cloudBackend = provider->current();
				p.pgConnString = ComposeConnString(collect());
				p.updatedAt = QDateTime::currentDateTimeUtc();
				TeleForge::PersistPersonalityCore(p);
				TeleForge::Sync::RestartWatcher(&controller->session());
				controller->showToast(tr::tf_SyncConnectionSaved(tr::now));
			});

			const auto test = inner->add(object_ptr<Ui::SettingsButton>(
				inner,
				tr::tf_SyncTestConnection(),
				st::settingsButtonNoIcon));
			test->setClickedCallback([=] {
				const auto text = ComposeConnString(collect());
				const auto cb = [=](bool ok, QString error) {
					controller->showToast(ok
						? tr::tf_SyncConnectionOk(tr::now)
						: (error.isEmpty()
							? tr::tf_SyncConnectionFailed(tr::now)
							: error));
				};
				if (provider->current() == 2) {
					TeleForge::Sync::MySqlTestConnection(text, cb);
				} else {
					TeleForge::Sync::PgTestConnection(text, cb);
				}
			});

			const auto archivePassword = addPassword(
				tr::tf_SyncArchivePlaceholder(tr::now),
				QString());
			const auto archiveSave = inner->add(
				object_ptr<Ui::SettingsButton>(
					inner,
					tr::tf_SyncArchiveSave(),
					st::settingsButtonNoIcon));
			archiveSave->setClickedCallback([=] {
				const auto passphrase = archivePassword->getLastText()
					.trimmed()
					.toUtf8();
				if (passphrase.isEmpty()) {
					return;
				}
				TeleForge::Sync::setArchivePassphrase(
					&controller->session(),
					passphrase,
					[=](bool ok, QString error) {
						controller->showToast(ok
							? tr::tf_SyncArchiveSaved(tr::now)
							: (error.isEmpty()
								? tr::tf_SyncArchiveFailed(tr::now)
								: error));
					});
			});

			AddSettingsHint(inner, rpl::single(u"Bootstrap export uses the connection fields and archive passphrase above; SSH settings are not included. Bootstrap files require verified TLS, but these settings do not configure or verify TLS. Import can fill the connection fields after confirmation; save separately to persist them."_q));
			const auto bootstrapExport = inner->add(
				object_ptr<Ui::SettingsButton>(
					inner,
					rpl::single(u"Export encrypted bootstrap file"_q),
					st::settingsButtonNoIcon));
			const auto bootstrapImport = inner->add(
				object_ptr<Ui::SettingsButton>(
					inner,
					rpl::single(u"Import encrypted bootstrap file"_q),
					st::settingsButtonNoIcon));
			const auto alive = QPointer<QWidget>(inner);
			const auto recoveryWrap = inner->add(
				object_ptr<Ui::SlideWrap<Ui::SettingsButton>>(
					inner,
					object_ptr<Ui::SettingsButton>(
						inner,
						rpl::single(u"Recover PostgreSQL archive to staging"_q),
						st::settingsButtonNoIcon)));
			recoveryWrap->toggleOn(provider->value() | rpl::map([](int b) {
				return b == 1;
			}));
			recoveryWrap->finishAnimating();
			const auto weakController = base::make_weak(controller);
			recoveryWrap->entity()->setClickedCallback([=] {
				controller->show(Ui::MakeConfirmBox({
					.text = u"Read the archive for this account from the saved PostgreSQL connection using the saved archive key? Recovered events are stored unencrypted in a separate local staging file. Nothing will be merged into the live database."_q,
					.confirmed = [=](Fn<void()> &&close) {
						const auto guard = weakController;
						const auto page = alive;
						close();
						if (!page || !guard) return;
						guard->showToast(u"Starting archive recovery…"_q);
						TeleForge::Sync::recoverArchiveToStaging(
							&guard->session(),
							[guard](bool ok, QString message) {
								if (!guard) return;
								guard->show(Ui::MakeInformBox(ok
									? std::move(message)
									: u"Recovery did not complete.\n\n%1"_q.arg(message)));
							});
					},
					.confirmText = rpl::single(u"Recover to staging"_q),
				}));
			});
			bootstrapExport->setClickedCallback([=] {
				namespace Config = TeleForge::Sync::BootstrapConfig;
				namespace Crypto = TeleForge::Sync::BootstrapCrypto;
				const auto portText = port->getLastText().trimmed();
				auto portOk = false;
				const auto portValue = portText.toUInt(&portOk);
				const auto passphrase = archivePassword->getLastText().trimmed().toUtf8();
				if ((provider->current() != 1 && provider->current() != 2)
					|| !portOk || !portValue || portValue > 65535 || passphrase.isEmpty()) {
					controller->showToast(u"Enter a valid port and archive passphrase."_q);
					return;
				}
				auto config = Config::External();
				config.engine = (provider->current() == 2)
					? Config::External::Engine::MySQL
					: Config::External::Engine::PostgreSQL;
				config.host = host->getLastText().trimmed().toUtf8().toStdString();
				config.port = uint16_t(portValue);
				config.database = db->getLastText().trimmed().toUtf8().toStdString();
				config.user = user->getLastText().trimmed().toUtf8().toStdString();
				config.password = password->getLastText().toUtf8().toStdString();
				auto plaintext = Config::Serialize(Config::Config(std::move(config)));
				if (!plaintext) {
					controller->showToast(u"Invalid bootstrap connection fields."_q);
					return;
				}
				crl::async([=, plaintext = std::move(*plaintext), pass = passphrase.toStdString()] {
					auto envelope = Crypto::Encrypt(plaintext, pass);
					crl::on_main([=, envelope = std::move(envelope)] {
						if (!alive) return;
						if (!envelope) {
							controller->showToast(u"Bootstrap encryption failed."_q);
							return;
						}
						FileDialog::GetWritePath(
							Core::App().getFileDialogParent(),
							u"Export encrypted bootstrap file"_q,
							u"Bootstrap files (*.tfboot);;"_q + FileDialog::AllFilesFilter(),
							QString(),
							[=](QString &&path) {
								if (!alive || path.isEmpty()) return;
								crl::async([=] {
									auto file = QSaveFile(path);
									const auto ok = file.open(QIODevice::WriteOnly)
										&& file.write(envelope->data(), qint64(envelope->size())) == qint64(envelope->size())
										&& file.commit();
									crl::on_main([=] {
										if (alive) controller->showToast(ok
											? u"Encrypted bootstrap file exported."_q
											: u"Could not write bootstrap file."_q);
									});
								});
							});
					});
				});
			});
			bootstrapImport->setClickedCallback([=] {
				namespace Config = TeleForge::Sync::BootstrapConfig;
				namespace Crypto = TeleForge::Sync::BootstrapCrypto;
				if (archivePassword->getLastText().trimmed().isEmpty()) {
					controller->showToast(u"Enter the archive passphrase."_q);
					return;
				}
				FileDialog::GetOpenPath(
					Core::App().getFileDialogParent(),
					u"Import encrypted bootstrap file"_q,
					u"Bootstrap files (*.tfboot);;"_q + FileDialog::AllFilesFilter(),
					[=](const FileDialog::OpenResult &result) {
						if (!alive) return;
						if (result.paths.size() != 1 || !result.remoteContent.isEmpty()) {
							controller->showToast(u"Choose a local bootstrap file."_q);
							return;
						}
						const auto pass = archivePassword->getLastText().trimmed().toUtf8().toStdString();
						if (pass.empty()) {
							controller->showToast(u"Enter the archive passphrase."_q);
							return;
						}
						const auto path = result.paths.front();
						crl::async([=] {
							constexpr auto kMaxEnvelope = 16 * 1024 * 1024 + 51;
							auto file = QFile(path);
							auto config = std::optional<Config::Config>();
							if (file.open(QIODevice::ReadOnly)) {
								const auto bytes = file.read(kMaxEnvelope + 1);
								if (file.error() == QFileDevice::NoError && bytes.size() <= kMaxEnvelope) {
									const auto plain = Crypto::Decrypt(
										std::string_view(bytes.constData(), size_t(bytes.size())), pass);
									if (plain) config = Config::Parse(*plain);
								}
							}
							crl::on_main([=, config = std::move(config)] {
								if (!alive) return;
								if (!config) {
									controller->showToast(u"Could not verify bootstrap file or passphrase."_q);
									return;
								}
								const auto external = std::get_if<Config::External>(&*config);
								if (!external) {
									controller->showToast(u"Local SQLite bootstrap configurations are not supported here."_q);
									return;
								}
								const auto mysql = external->engine == Config::External::Engine::MySQL;
								const auto decode = [](const std::string &value) {
									return QString::fromUtf8(value.data(), int(value.size()));
								};
								const auto representable = [&](const std::string &value) {
									const auto text = decode(value);
									return text.toUtf8().toStdString() == value
										&& !text.contains(QRegularExpression(mysql
											? u"[\\s;]"_q
											: u"[\\s;'\\\\]"_q));
								};
								if (!representable(external->host)
									|| !representable(external->database)
									|| !representable(external->user)
									|| !representable(external->password)) {
									controller->showToast(u"Bootstrap fields cannot be represented safely by the current connection settings."_q);
									return;
								}
								const auto imported = ParsedConn{
									.host = decode(external->host),
									.port = QString::number(external->port),
									.db = decode(external->database),
									.user = decode(external->user),
									.password = decode(external->password),
								};
								controller->show(Ui::MakeConfirmBox({
									.text = mysql
										? u"Replace the editable connection fields with the imported MySQL settings?"_q
										  u" Changes are not saved or connected automatically. TLS and any certificate reference are not configured; verify TLS separately."_q
										: u"Replace the editable connection fields with the imported PostgreSQL settings?"_q
										  u" Changes are not saved or connected automatically. TLS and any certificate reference are not configured; verify TLS separately."_q,
									.confirmed = [=](Fn<void()> &&close) {
										if (alive) {
											*provider = mysql ? 2 : 1;
											host->setText(imported.host);
											port->setText(imported.port);
											db->setText(imported.db);
											user->setText(imported.user);
											password->setText(imported.password);
											controller->showToast(u"Connection fields filled. Save to persist them."_q);
										}
										close();
									},
									.confirmText = rpl::single(u"Fill fields"_q),
								}));
							});
						});
					});
			});

			const auto exportAll = inner->add(
				object_ptr<Ui::SettingsButton>(
					inner,
					tr::tf_SyncExportAll(),
					st::settingsButtonNoIcon));
			exportAll->setClickedCallback([=] {
				TeleForge::UI::ShowUploadProgress(0, 1);
				TeleForge::Sync::uploadNow(
					&controller->session(),
					[=](QString msg) {
						controller->showToast(msg);
						TeleForge::UI::HideUploadProgress();
					},
					[=](int done, int total) {
						TeleForge::UI::ShowUploadProgress(done, total);
					});
			});

			// --- SSH tunnel (optional; applies to whichever DB backend is
			// active above, so the DB itself never needs a public port). ---
			ayu.base().addSkip();
			AddSettingsHint(inner, tr::tf_SyncSshHint());

			const auto sshEnabled = inner->lifetime()
				.make_state<rpl::variable<bool>>(core.sshTunnelEnabled);
			AddToggle(
				inner,
				tr::tf_SyncSshToggle(),
				[=] { return sshEnabled->current(); },
				[=](bool v) {
					*sshEnabled = v;
					auto p = TeleForge::LoadPersonalityCore().value_or(
						TeleForge::DefaultPersonalityCore());
					p.sshTunnelEnabled = v;
					p.updatedAt = QDateTime::currentDateTimeUtc();
					TeleForge::PersistPersonalityCore(p);
				});

			const auto sshWrap = inner->add(
				object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
					inner,
					object_ptr<Ui::VerticalLayout>(inner)));
			const auto sshInner = sshWrap->entity();

			AddSettingsHint(sshInner, tr::tf_SyncSshTarget());
			const auto sshTarget = sshInner->add(
				object_ptr<Ui::InputField>(
					sshInner,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{ core.sshTunnelTarget }),
				st::boxRowPadding);

			AddSettingsHint(sshInner, tr::tf_SyncSshIdentity());
			const auto sshIdentity = sshInner->add(
				object_ptr<Ui::InputField>(
					sshInner,
					st::defaultInputField,
					Ui::InputField::Mode::SingleLine,
					rpl::single(QString()),
					TextWithTags{ core.sshTunnelIdentityFile }),
				st::boxRowPadding);
			const auto browseIdentity = sshInner->add(
				object_ptr<Ui::SettingsButton>(
					sshInner,
					tr::tf_SyncBrowseKey(),
					st::settingsButtonNoIcon));
			browseIdentity->setClickedCallback([=] {
				FileDialog::GetOpenPath(
					Core::App().getFileDialogParent(),
					tr::tf_SyncSshKeyDialog(tr::now),
					tr::tf_FileFilterAllFiles(tr::now),
					[=](const FileDialog::OpenResult &result) {
						if (!result.paths.isEmpty()) {
							sshIdentity->setText(result.paths.front());
						}
					});
			});

			const auto persistSsh = [=] {
				auto p = TeleForge::LoadPersonalityCore().value_or(
					TeleForge::DefaultPersonalityCore());
				p.sshTunnelTarget = sshTarget->getLastText().trimmed();
				p.sshTunnelIdentityFile = sshIdentity->getLastText().trimmed();
				p.updatedAt = QDateTime::currentDateTimeUtc();
				TeleForge::PersistPersonalityCore(p);
			};
			for (const auto field : { sshTarget, sshIdentity }) {
				field->focusedChanges(
				) | rpl::on_next([=](bool focused) {
					if (!focused) {
						persistSsh();
					}
				}, field->lifetime());
			}

			sshWrap->toggleOn(sshEnabled->value());
			sshWrap->finishAnimating();

			ayu.base().addSkip();
			ayu.base().addDividerText(tr::tf_SyncSshHintLong());

			connWrap->toggleOn(provider->value() | rpl::map([](int b) {
				return b != 0;
			}));
			connWrap->finishAnimating();
		}, [](const SearchContext &) {});
	});
});

} // namespace

rpl::producer<QString> TeleForgeSync::title() {
	return tr::tf_CategoryTeleForgeSync();
}

TeleForgeSync::TeleForgeSync(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

void TeleForgeSync::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

Type TeleForgeSyncId() {
	return TeleForgeSync::Id();
}

} // namespace Settings
