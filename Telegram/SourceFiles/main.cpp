/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "core/launcher.h"

#ifdef _WIN32
#include <cstdlib>
#endif // _WIN32

extern "C" {
#include <openssl/crypto.h>
} // extern "C"

#ifdef _WIN32
namespace {

void __cdecl ConfigureOpenSslIa32Cap() {
	char *existing = nullptr;
	size_t len = 0;
	if (_dupenv_s(&existing, &len, "OPENSSL_ia32cap") == 0 && existing) {
		std::free(existing);
		return;
	}
	// Disable AVX-512F/BW/VL/IFMA paths in OpenSSL x86_64/rsaz while keeping
	// AVX2, AES-NI and SHA extensions active for Zen 4 stability during SRP 2FA.
	_putenv_s("OPENSSL_ia32cap", ":~0xc0210000");
}

} // namespace

#pragma section(".CRT$XCE", read)
extern "C" __declspec(allocate(".CRT$XCE"))
void (__cdecl *const aerogram_configure_openssl_ia32cap)(void) =
	ConfigureOpenSslIa32Cap;
#ifdef _WIN64
#pragma comment(linker, "/include:aerogram_configure_openssl_ia32cap")
#else
#pragma comment(linker, "/include:_aerogram_configure_openssl_ia32cap")
#endif // _WIN64
#endif // _WIN32

int main(int argc, char *argv[]) {
#ifdef _WIN32
	ConfigureOpenSslIa32Cap();
#endif // _WIN32
	// OpenSSL's own atexit handler runs OPENSSL_cleanup() on the main thread
	// and frees the library globals while detached background tasks can still
	// be inside OpenSSL, so an ordinary quit can fault on a worker thread.
	// Suppressing that registration leaves the library state alive until the
	// process exits, which is the trade we want: the OS reclaims it anyway.
	OPENSSL_init_crypto(OPENSSL_INIT_NO_ATEXIT, nullptr);

	const auto launcher = Core::Launcher::Create(argc, argv);
	return launcher ? launcher->exec() : 1;
}
