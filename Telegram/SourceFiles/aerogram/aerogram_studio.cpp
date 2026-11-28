/*
This file is part of AeroGram Desktop (based on Telegram Desktop).
*/
#include "aerogram/aerogram_studio.h"

#include "base/flat_set.h"
#include "base/qt/qt_common_adapters.h"
#include "core/application.h"
#include "core/file_utilities.h"
#include "core/version.h"
#include "data/data_channel.h"
#include "data/data_chat.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "dialogs/dialogs_indexed_list.h"
#include "dialogs/dialogs_row.h"
#include "history/history.h"
#include "lang/lang_keys.h"
#include "main/main_domain.h"
#include "main/main_session.h"
#include "settings/cloud_password/settings_cloud_password_common.h"
#include "settings/settings_common.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_controller.h"
#include "window/window_session_controller.h"

#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_menu_icons.h"
#include "styles/style_settings.h"

#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace AeroGram {
namespace {

struct StudioState {
	bool loaded = false;
	bool ghostBlur = false;
	QString pinHash;
	base::flat_set<uint64> hiddenPeers;
};

StudioState &State() {
	static StudioState s;
	return s;
}

QString ConfigPath() {
	return cWorkingDir() + u"tdata/aerogram_studio.json"_q;
}

QString HashPin(const QString &pin) {
	const auto trimmed = pin.trimmed();
	if (trimmed.isEmpty()) {
		return QString();
	}
	const auto payload = QByteArray("aerogram-vault-v1:") + trimmed.toUtf8();
	return QString::fromLatin1(
		QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
}

void EnsureLoaded() {
	auto &s = State();
	if (s.loaded) {
		return;
	}
	const auto dir = cWorkingDir();
	if (dir.isEmpty()) {
		return;
	}
	s.loaded = true;
	QFile f(ConfigPath());
	if (!f.open(QIODevice::ReadOnly)) {
		return;
	}
	const auto doc = QJsonDocument::fromJson(f.readAll());
	if (!doc.isObject()) {
		return;
	}
	const auto obj = doc.object();
	s.ghostBlur = obj.value(u"ghostBlur"_q).toBool(false);
	s.pinHash = obj.value(u"pinHash"_q).toString();
	const auto arr = obj.value(u"hiddenPeers"_q).toArray();
	for (const auto &v : arr) {
		bool ok = false;
		const auto id = v.toString().toULongLong(&ok);
		if (ok && id != 0) {
			s.hiddenPeers.emplace(id);
		}
	}
}

void SaveConfig() {
	EnsureLoaded();
	const auto dir = cWorkingDir();
	if (dir.isEmpty()) {
		return;
	}
	QDir().mkpath(dir + u"tdata"_q);
	const auto &s = State();
	QJsonArray arr;
	for (const auto id : s.hiddenPeers) {
		arr.append(QString::number(id));
	}
	QJsonObject obj;
	obj.insert(u"ghostBlur"_q, s.ghostBlur);
	obj.insert(u"pinHash"_q, s.pinHash);
	obj.insert(u"hiddenPeers"_q, arr);
	QFile f(ConfigPath());
	if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
	}
}

void RepaintAllWindows() {
	Core::App().refreshApplicationIcon();
	if (const auto w = Core::App().activeWindow()) {
		w->widget()->update();
	}
}

void VerifyPinBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		Fn<void()> onSuccess) {
	box->setTitle(rpl::single(u"Maxfiy Chatlar Seyfi"_q));
	box->setWidth(st::boxWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Maxfiy Seyfni ochish uchun PIN kodingizni kiriting:"_q,
		st::boxLabel));

	const auto field = Settings::CloudPassword::AddPasswordField(
		content,
		rpl::single(u"PIN kod (kamida 4 belgi)"_q),
		QString(),
		st::settingLocalPasscodeInputField);
	const auto error = Settings::CloudPassword::AddError(
		content,
		field,
		st::settingLocalPasscodeError,
		st::changePhoneDescriptionPadding);

	const auto submit = [=] {
		const auto entered = field->text().trimmed();
		if (Vault::MatchesPin(entered)) {
			const auto weak = base::make_weak(box);
			if (onSuccess) {
				onSuccess();
			}
			if (const auto strong = weak.get()) {
				strong->closeBox();
			}
			return;
		}
		field->setFocus();
		field->selectAll();
		field->showError();
		error->setText(u"PIN kod noto‘g‘ri!"_q);
		error->show();
	};

	QObject::connect(field, &Ui::MaskedInputField::submitted, submit);
	box->addButton(rpl::single(u"Ochish"_q), submit);
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	box->setFocusCallback([=] { field->setFocusFast(); });
}

void SetPinBox(
		not_null<Ui::GenericBox*> box,
		Fn<void()> onDone) {
	box->setTitle(rpl::single(Vault::HasPin()
		? u"Maxfiy Seyf PIN kodini o‘zgartirish"_q
		: u"Maxfiy Seyf PIN kodini o‘rnatish"_q));
	box->setWidth(st::boxWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Kamida 4 ta raqam yoki harfdan iborat PIN kiriting. Qidiruv maydoniga shu PIN ni yozsangiz Seyf darhol ochiladi:"_q,
		st::boxLabel));

	const auto field = Settings::CloudPassword::AddPasswordField(
		content,
		rpl::single(u"Yangi PIN kod"_q),
		QString(),
		st::settingLocalPasscodeInputField);
	const auto error = Settings::CloudPassword::AddError(
		content,
		field,
		st::settingLocalPasscodeError,
		st::changePhoneDescriptionPadding);

	const auto submit = [=] {
		const auto pin = field->text().trimmed();
		if (pin.size() < 4) {
			field->showError();
			error->setText(u"Kamida 4 ta belgi kiriting."_q);
			error->show();
			return;
		}
		EnsureLoaded();
		State().pinHash = HashPin(pin);
		SaveConfig();
		const auto weak = base::make_weak(box);
		if (onDone) {
			onDone();
		}
		if (const auto strong = weak.get()) {
			strong->closeBox();
		}
	};

	QObject::connect(field, &Ui::MaskedInputField::submitted, submit);
	box->addButton(tr::lng_settings_save(), submit);
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	box->setFocusCallback([=] { field->setFocusFast(); });
}

void AddChatPickerBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	box->setTitle(rpl::single(u"Chatni Maxfiy Seyfga yashirish"_q));
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Asosiy ro‘yxatdan yashiriladigan suhbatni tanlang (istalgan chatga o‘ng tugma bosib ham yashirish mumkin):"_q,
		st::boxLabel));
	Ui::AddSkip(content);

	const auto list = controller->session().data().chatsList()->indexed();
	auto shownCount = 0;
	for (const auto &row : *list) {
		const auto history = row->history();
		if (!history || Vault::IsHidden(history->peer->id.value)) {
			continue;
		}
		const auto peer = history->peer;
		const auto name = peer->isSelf()
			? tr::lng_saved_messages(tr::now)
			: peer->name();
		Settings::AddButtonWithIcon(
			content,
			rpl::single(name),
			st::settingsButton,
			{ &st::menuIconLock }
		)->setClickedCallback([=, weak = base::make_weak(box)] {
			EnsureLoaded();
			State().hiddenPeers.emplace(peer->id.value);
			SaveConfig();
			history->updateChatListExistence();
			controller->showToast(u"Chat Maxfiy Seyfga yashirildi"_q);
			if (const auto strong = weak.get()) {
				strong->closeBox();
			}
			Vault::ShowVaultBox(controller, true);
		});
		if (++shownCount >= 35) {
			break;
		}
	}
	if (!shownCount) {
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Yashirish uchun faol chatlar topilmadi."_q,
			st::boxLabel));
	}
	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

void BuildVaultBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	box->setTitle(rpl::single(u"Maxfiy Chatlar Seyfi"_q));
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Yashirilgan chatlar umumiy ro‘yxat, qidiruv va bildirishnomalardan yashiriladi. Tez ochish: Ctrl+Shift+H yoki Qidiruvga PIN yozing."_q,
		st::boxLabel));
	Ui::AddSkip(content);

	Settings::AddButtonWithIcon(
		content,
		rpl::single(u"+ Chatni seyfga qo‘shish"_q),
		st::settingsButton,
		{ &st::menuIconShowInFolder }
	)->setClickedCallback([=, weak = base::make_weak(box)] {
		if (const auto strong = weak.get()) {
			strong->closeBox();
		}
		controller->show(Box(AddChatPickerBox, controller));
	});

	Settings::AddButtonWithIcon(
		content,
		rpl::single(u"PIN kodni o‘zgartirish"_q),
		st::settingsButton,
		{ &st::menuIconLock }
	)->setClickedCallback([=] {
		Vault::ShowSetPinBox(controller, [=] {
			controller->showToast(u"PIN kod yangilandi"_q);
		});
	});

	Ui::AddDivider(content);
	Ui::AddSkip(content);

	const auto ids = Vault::HiddenPeerIds();
	if (ids.empty()) {
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Seyf hozircha bo‘sh. Istalgan chat ustiga o‘ng tugma bosib «Maxfiy seyfga yashirish» ni tanlang."_q,
			st::boxLabel));
	} else {
		for (const auto rawId : ids) {
			const auto peer = controller->session().data().peer(PeerId(rawId));
			const auto name = peer->isSelf()
				? tr::lng_saved_messages(tr::now)
				: (peer->name().isEmpty()
					? u"Chat #%1"_q.arg(rawId)
					: peer->name());
			Settings::AddButtonWithLabel(
				content,
				rpl::single(name),
				rpl::single(u"Ochish"_q),
				st::settingsButton,
				{ &st::menuIconProfile }
			)->setClickedCallback([=, weak = base::make_weak(box)] {
				if (const auto strong = weak.get()) {
					strong->closeBox();
				}
				controller->showPeerHistory(peer);
			});

			Settings::AddButtonWithIcon(
				content,
				rpl::single(u"↑ «%1» ni seyfdan chiqarish"_q.arg(name)),
				st::settingsButton,
				{ &st::menuIconUnarchive }
			)->setClickedCallback([=, weak = base::make_weak(box)] {
				EnsureLoaded();
				State().hiddenPeers.remove(rawId);
				SaveConfig();
				controller->session().data().history(PeerId(rawId))->updateChatListExistence();
				controller->showToast(u"Chat umumiy ro‘yxatga qaytarildi"_q);
				if (const auto strong = weak.get()) {
					strong->closeBox();
				}
				Vault::ShowVaultBox(controller, true);
			});
		}
	}

	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

void BuildStudioBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	box->setTitle(rpl::single(u"AeroGram Studio"_q));
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"AeroGram Desktop %1 — rasmiy Telegram C++/Qt dvigatelida qurilgan maxfiy va tezkor mijoz."_q
			.arg(QString::fromLatin1(AppVersionStr)),
		st::boxLabel));
	Ui::AddSkip(content);

	Ui::AddSubsectionTitle(content, rpl::single(u"Maxfiy Seyf & Xavfsizlik"_q));

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Maxfiy Chatlar Seyfi (Ctrl+Shift+H)"_q),
		rpl::single(u"%1 ta yashirin"_q.arg(Vault::HiddenPeerIds().size())),
		st::settingsButton,
		{ &st::menuIconLock }
	)->setClickedCallback([=] {
		Vault::ShowVaultBox(controller, false);
	});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(Vault::HasPin()
			? u"Seyf PIN kodini o‘zgartirish"_q
			: u"Seyf PIN kodini o‘rnatish"_q),
		rpl::single(Vault::HasPin() ? u"O‘rnatilgan"_q : u"Yo‘q"_q),
		st::settingsButton,
		{ &st::menuIconManage }
	)->setClickedCallback([=] {
		Vault::ShowSetPinBox(controller, [=] {
			controller->showToast(u"Maxfiy Seyf PIN kodi saqlandi"_q);
		});
	});

	const auto ghostToggle = Settings::AddButtonWithIcon(
		content,
		rpl::single(u"Ghost Blur (chatlarni xiralashtirish)"_q),
		st::settingsButton,
		{ &st::menuIconArchive }
	);
	ghostToggle->toggleOn(
		rpl::single(Studio::GhostBlurEnabled())
	)->toggledChanges(
	) | rpl::on_next([=](bool enabled) {
		Studio::SetGhostBlurEnabled(enabled);
		controller->showToast(enabled
			? u"Ghost Blur yoqildi — chat nomlari sichqoncha borguncha berkitiladi"_q
			: u"Ghost Blur o‘chirildi"_q);
	}, ghostToggle->lifetime());

	Ui::AddSkip(content);
	Ui::AddDivider(content);
	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, rpl::single(u"Akkauntlar & Ekotizim"_q));

	const auto accCount = int(Core::App().domain().accounts().size());
	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Cheksiz Akkauntlar"_q),
		rpl::single(u"%1 / %2 faol"_q.arg(accCount).arg(Main::Domain::kMaxAccounts)),
		st::settingsButton,
		{ &st::menuIconProfile }
	)->setClickedCallback([=] {
		controller->showToast(
			u"Cheksiz ko‘p akkaunt rejimi faol (%1 tagacha profil)"_q
				.arg(Main::Domain::kMaxAccounts));
	});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"Alohida TV uchun (46 ta jonli kanal)"_q),
		rpl::single(u"aerogram.website/tv"_q),
		st::settingsButton,
		{ &st::menuIconChannel }
	)->setClickedCallback([=] {
		File::OpenUrl(u"https://aerogram.website/tv/"_q);
	});

	Settings::AddButtonWithLabel(
		content,
		rpl::single(u"AeroGram Rasmiy Sayt"_q),
		rpl::single(u"aerogram.website"_q),
		st::settingsButton,
		{ &st::menuIconShowInFolder }
	)->setClickedCallback([=] {
		File::OpenUrl(u"https://aerogram.website/desktop/"_q);
	});

	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

} // namespace

namespace Studio {

bool GhostBlurEnabled() {
	EnsureLoaded();
	return State().ghostBlur;
}

void SetGhostBlurEnabled(bool enabled) {
	EnsureLoaded();
	if (State().ghostBlur == enabled) {
		return;
	}
	State().ghostBlur = enabled;
	SaveConfig();
	RepaintAllWindows();
}

void ShowStudioBox(not_null<Window::SessionController*> controller) {
	controller->show(Box(BuildStudioBox, controller));
}

} // namespace Studio

namespace Vault {

bool HasPin() {
	EnsureLoaded();
	return !State().pinHash.isEmpty();
}

bool MatchesPin(const QString &query) {
	EnsureLoaded();
	if (State().pinHash.isEmpty()) {
		return false;
	}
	return HashPin(query) == State().pinHash;
}

bool IsHidden(uint64 peerId) {
	EnsureLoaded();
	return State().hiddenPeers.contains(peerId);
}

std::vector<uint64> HiddenPeerIds() {
	EnsureLoaded();
	return std::vector<uint64>(
		State().hiddenPeers.begin(),
		State().hiddenPeers.end());
}

void ToggleHidden(
		not_null<Window::SessionController*> controller,
		not_null<History*> history) {
	EnsureLoaded();
	const auto rawId = history->peer->id.value;
	if (State().hiddenPeers.contains(rawId)) {
		State().hiddenPeers.remove(rawId);
		SaveConfig();
		history->updateChatListExistence();
		controller->showToast(u"Chat umumiy ro‘yxatga qaytarildi"_q);
		return;
	}
	const auto doHide = [=] {
		EnsureLoaded();
		State().hiddenPeers.emplace(rawId);
		SaveConfig();
		history->updateChatListExistence();
		controller->showToast(
			u"Chat Maxfiy Seyfga yashirildi — Qidiruvga PIN yozing yoki Ctrl+Shift+H bosing"_q);
	};
	if (!HasPin()) {
		ShowSetPinBox(controller, doHide);
	} else {
		doHide();
	}
}

void ShowVaultBox(
		not_null<Window::SessionController*> controller,
		bool verified) {
	EnsureLoaded();
	if (!HasPin()) {
		ShowSetPinBox(controller, [=] {
			controller->show(Box(BuildVaultBox, controller));
		});
		return;
	}
	if (!verified) {
		controller->show(Box(VerifyPinBox, controller, [=] {
			controller->show(Box(BuildVaultBox, controller));
		}));
		return;
	}
	controller->show(Box(BuildVaultBox, controller));
}

void ShowSetPinBox(
		not_null<Window::SessionController*> controller,
		Fn<void()> onDone) {
	controller->show(Box(SetPinBox, std::move(onDone)));
}

} // namespace Vault

} // namespace AeroGram
