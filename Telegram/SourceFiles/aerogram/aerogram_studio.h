/*
This file is part of AeroGram Desktop (based on Telegram Desktop).
*/
#pragma once

#include "base/basic_types.h"

#include <QtCore/QString>
#include <vector>

class History;
class HistoryItem;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace AeroGram {

namespace Studio {

[[nodiscard]] bool GhostBlurEnabled();
void SetGhostBlurEnabled(bool enabled);

[[nodiscard]] bool StealthModeEnabled();
void SetStealthModeEnabled(bool enabled);

[[nodiscard]] bool VaultSubtleNotify();
void SetVaultSubtleNotify(bool enabled);

[[nodiscard]] bool ScreenshotProtectionEnabled();
void SetScreenshotProtectionEnabled(bool enabled);
[[nodiscard]] rpl::producer<bool> ScreenshotProtectionValue();

[[nodiscard]] bool GhostDontReadMessages();
void SetGhostDontReadMessages(bool enabled);

[[nodiscard]] bool GhostDontSendTyping();
void SetGhostDontSendTyping(bool enabled);

[[nodiscard]] bool GhostStayOffline();
void SetGhostStayOffline(bool enabled);

[[nodiscard]] bool GhostHideStoryViews();
void SetGhostHideStoryViews(bool enabled);

[[nodiscard]] bool AnyGhostEnabled();
void SetAllGhostEnabled(bool enabled);

[[nodiscard]] bool SaveDeletedMessages();
void SetSaveDeletedMessages(bool enabled);

[[nodiscard]] bool SaveEditHistory();
void SetSaveEditHistory(bool enabled);

[[nodiscard]] bool SaveOnceMedia();
void SetSaveOnceMedia(bool enabled);

[[nodiscard]] bool ForwardWithoutAuthor();
void SetForwardWithoutAuthor(bool enabled);

[[nodiscard]] bool ForwardWithoutCaption();
void SetForwardWithoutCaption(bool enabled);

[[nodiscard]] bool ConfirmBeforeCall();
void SetConfirmBeforeCall(bool enabled);

[[nodiscard]] bool ShowSecondsInTime();
void SetShowSecondsInTime(bool enabled);

[[nodiscard]] bool HdCallQuality();
void SetHdCallQuality(bool enabled);

[[nodiscard]] bool LowMemoryMode();
void SetLowMemoryMode(bool enabled);

void ApplyStartupOptimizations();
void TrimMemoryNow(bool aggressive = false);

void ResetAllSettings();

void ShowStudioBox(not_null<Window::SessionController*> controller);

} // namespace Studio

namespace Archive {

void RecordDeleted(not_null<const HistoryItem*> item);
[[nodiscard]] bool IsDeleted(FullMsgId id);

void MarkOnceSaved(FullMsgId id);
[[nodiscard]] bool IsOnceSaved(FullMsgId id);

void RecordEdit(
	not_null<const HistoryItem*> item,
	const QString &oldRawText,
	TextWithEntities &newText);

void ShowDeletedBox(not_null<Window::SessionController*> controller);
void ShowEditsBox(not_null<Window::SessionController*> controller);

void SaveItemToSavedMessages(
	not_null<Window::SessionController*> controller,
	not_null<HistoryItem*> item);

} // namespace Archive

namespace Vault {

struct UnreadSummary {
	int totalUnread = 0;
	int unreadChats = 0;
	QString latestSender;
	uint64 latestPeerId = 0;
};

[[nodiscard]] bool HasPin();
[[nodiscard]] bool MatchesPin(const QString &query);
[[nodiscard]] bool IsHidden(uint64 peerId);
[[nodiscard]] std::vector<uint64> HiddenPeerIds();

[[nodiscard]] UnreadSummary CollectUnreadSummary(not_null<Main::Session*> session);
[[nodiscard]] QString CompactUnreadText(
	const UnreadSummary &summary,
	bool stealth);
[[nodiscard]] QString FormatNotificationSender(not_null<HistoryItem*> item);
[[nodiscard]] rpl::producer<> Changed();
void NotifyChanged();

void ToggleHidden(
	not_null<Window::SessionController*> controller,
	not_null<History*> history);

void ShowVaultBox(
	not_null<Window::SessionController*> controller,
	bool verified = false);

void ShowSetPinBox(
	not_null<Window::SessionController*> controller,
	Fn<void()> onDone = nullptr);

} // namespace Vault

namespace Updates {

inline constexpr auto kAeroReleaseVersion = "1.5.1";

struct ReleaseInfo {
	bool checked = false;
	bool checking = false;
	bool available = false;
	bool dismissed = false;
	QString tag;
	QString notes;
	QString downloadUrl;
	QString htmlUrl;
	qint64 sizeBytes = 0;
};

void Start();
void CheckNow(Fn<void(bool available)> onDone = nullptr);
[[nodiscard]] ReleaseInfo Current();
void DismissCurrent();
[[nodiscard]] rpl::producer<> Changed();
void ShowUpdateBox(not_null<Window::SessionController*> controller);

} // namespace Updates

} // namespace AeroGram
