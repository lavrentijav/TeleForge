// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#include "tfc/ui/settings/settings_main.h"

#include "settings/sections/settings_main.h"
#include "lang_auto.h"
#include "tfc/tf_settings.h"
#include "tfc/ui/boxes/archive_search_box.h"
#include "tfc/ui/tf_logo.h"
#include "tfc/ui/settings/settings_appearance.h"
#include "tfc/ui/settings/settings_tf.h"
#include "tfc/ui/settings/settings_spy.h"
#include "tfc/ui/settings/settings_chats.h"
#include "tfc/ui/settings/settings_filters.h"
#include "tfc/ui/settings/settings_general.h"
#include "tfc/ui/settings/settings_other.h"
#include "tfc/ui/settings/settings_teleforge_ai.h"
#include "tfc/ui/settings/settings_teleforge_plugins.h"
#include "tfc/ui/settings/settings_teleforge_sync.h"
#include "tfc/utils/official_resources.h"
#include "core/version.h"
#include "settings/settings_builder.h"
#include "settings/settings_common.h"
#include "styles/style_tf_settings.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "window/window_session_controller_link_info.h"

#include <QDesktopServices>

namespace Settings {

using namespace Builder;

namespace {

void BuildLogo(SectionBuilder &builder) {
	builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
		auto logo = object_ptr<Ui::RpWidget>(ctx.container);
		const auto logoRaw = logo.data();
		logoRaw->resize(
			QSize(st::settingsCloudPasswordIconSize,
				st::settingsCloudPasswordIconSize));
		logoRaw->setNaturalWidth(st::settingsCloudPasswordIconSize);
		logoRaw->paintRequest(
		) | rpl::on_next([=] {
			auto p = QPainter(logoRaw);
			const auto image = TeleForgeAssets::currentAppLogoPad();
			if (!image.isNull()) {
				const auto size = st::settingsCloudPasswordIconSize;
				const auto scaled = image.scaled(
					size * style::DevicePixelRatio(),
					size * style::DevicePixelRatio(),
					Qt::KeepAspectRatio,
					Qt::SmoothTransformation);
				p.drawImage(QRect(0, 0, size, size), scaled);
			}
		}, logoRaw->lifetime());
		return { .widget = std::move(logo), .align = style::al_top };
	});
}

void BuildVersionInfo(SectionBuilder &builder) {
	builder.add([](const WidgetContext &ctx) -> SectionBuilder::WidgetToAdd {
		return {
			.widget = object_ptr<Ui::FlatLabel>(
				ctx.container,
				rpl::single(tr::tf_VersionLine(
					tr::now,
					lt_version,
					QString::fromLatin1(AppVersionStr))),
				st::boxTitle),
			.align = style::al_top,
		};
	});

	builder.addSkip();

}

void BuildCategories(SectionBuilder &builder) {
	const auto controller = builder.controller();
	builder.addSkip();
	builder.addSkip();
	builder.addSkip();
	builder.addSkip();
	builder.addDivider();
	builder.addSkip();

	builder.addSubsectionTitle(tr::tf_CategoriesHeader());

	builder.addSectionButton({
		.title = tr::tf_GhostModeToggle(),
		.targetSection = TfGhost::Id(),
		.icon = { &st::menuIconGroupReactions },
	});
	builder.addButton({
		.id = u"archive-search"_q,
		.title = tr::tf_CategoryArchiveSearch(),
		.icon = { &st::menuIconSearch },
		.onClick = [=] {
			ShowArchiveSearch(controller);
		},
	});
	builder.addSectionButton({
		.title = tr::tf_CategorySpy(),
		.targetSection = TfSpy::Id(),
		.icon = { &st::menuIconShowAll },
	});
	builder.addSectionButton({
		.title = tr::tf_CategoryGeneral(),
		.targetSection = TfGeneral::Id(),
		.icon = { &st::menuIconShowAll },
	});
	builder.addSectionButton({
		.title = tr::tf_CategoryChats(),
		.targetSection = TfChats::Id(),
		.icon = { &st::menuIconChatBubble },
	});
	builder.addSectionButton({
		.title = tr::tf_CategoryAppearance(),
		.targetSection = TfAppearance::Id(),
		.icon = { &st::menuIconPalette },
	});
	builder.addSectionButton({
		.title = tr::tf_CategoryFilters(),
		.targetSection = TfFilters::Id(),
		.icon = { &st::menuIconTagFilter },
	});
	builder.addSectionButton({
		.title = tr::tf_CategoryTeleForgeAi(),
		.targetSection = TeleForgeAi::Id(),
		.icon = { &st::menuIconIpAddress },
	});
	builder.addSectionButton({
		.title = tr::tf_CategoryTeleForgePlugins(),
		.targetSection = TeleForgePlugins::Id(),
		.icon = { &st::menuIconBot },
	});
	builder.addSectionButton({
		.title = tr::tf_CategoryTeleForgeSync(),
		.targetSection = TeleForgeSync::Id(),
		.icon = { &st::menuIconDownload },
	});
	builder.addSectionButton({
		.title = tr::tf_CategoryOther(),
		.targetSection = TfOther::Id(),
		.icon = { &st::menuIconFave },
	});
}

void BuildLinks(SectionBuilder &builder) {
	builder.addSkip();
	builder.addDivider();
	builder.addSkip();

	builder.addSubsectionTitle(tr::tf_LinksHeader());

	const auto controller = builder.controller();
	for (const auto &entry : TeleForge::OfficialResources::kEntries) {
		const auto title = [&] {
			using Type = TeleForge::OfficialResources::Type;
			if (entry.type == Type::Channel) {
				return tr::tf_LinksChannel();
			} else if (entry.type == Type::Chat) {
				return tr::tf_LinksChats();
			}
			return tr::tf_LinksDocumentation();
		}();
		const auto icon = [&] {
			using Type = TeleForge::OfficialResources::Type;
			if (entry.type == Type::Channel) {
				return &st::menuIconChannel;
			} else if (entry.type == Type::Chat) {
				return &st::menuIconChats;
			}
			return &st::menuIconIpAddress;
		}();

		builder.addButton({
			.id = QString::fromLatin1(entry.id),
			.title = title,
			.icon = { icon },
			.label = rpl::single(QString::fromLatin1(entry.label)),
			.onClick = [=] {
				if (*entry.usernameOrId) {
					controller->showPeerByLink(Window::PeerByLinkInfo{
						.usernameOrId = QString::fromLatin1(entry.usernameOrId),
					});
				} else {
					QDesktopServices::openUrl(QUrl(QString::fromLatin1(entry.url)));
				}
			},
		});
	}

	builder.addSkip();
}

const auto kMeta = BuildHelper({
	.id = TfMain::Id(),
	.parentId = MainId(),
	.title = &tr::tf_AyuPreferences,
	.icon = &st::menuIconPremium,
}, [](SectionBuilder &builder) {
	BuildLogo(builder);
	builder.addSkip();
	BuildVersionInfo(builder);
	BuildCategories(builder);
	BuildLinks(builder);
});

} // namespace

rpl::producer<QString> TfMain::title() {
	return tr::tf_AyuPreferences();
}

TfMain::TfMain(
	QWidget *parent,
	not_null<Window::SessionController*> controller)
: Section(parent, controller) {
	setupContent();
}

void TfMain::setupContent() {
	const auto content = Ui::CreateChild<Ui::VerticalLayout>(this);
	build(content, kMeta.build);
	Ui::ResizeFitChild(this, content);
}

Type TfMainId() {
	return TfMain::Id();
}

} // namespace Settings
