/*
This file is part of AeroGram Desktop (based on Telegram Desktop).
*/
#pragma once

#include "base/basic_types.h"

#include <QtCore/QString>
#include <vector>

class History;

namespace Window {
class SessionController;
} // namespace Window

namespace AeroGram {

namespace Studio {

[[nodiscard]] bool GhostBlurEnabled();
void SetGhostBlurEnabled(bool enabled);

void ShowStudioBox(not_null<Window::SessionController*> controller);

} // namespace Studio

namespace Vault {

[[nodiscard]] bool HasPin();
[[nodiscard]] bool MatchesPin(const QString &query);
[[nodiscard]] bool IsHidden(uint64 peerId);
[[nodiscard]] std::vector<uint64> HiddenPeerIds();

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

} // namespace AeroGram
