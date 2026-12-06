#include "Features/ScreenshotNativeCapture.h"
#include <iostream>
#include <stdexcept>

int main()
try {
	using ScreenshotNativeCapture::Control;
	const auto check = [](bool condition, const char* message) {
		if (!condition)
			throw std::runtime_error(message);
	};
	for (const bool initial : { false, true }) {
		bool native = initial;
		Control control;
		check(control.GetStatus().disabled && control.GetStatus().pending && !control.GetStatus().allowed, "fresh preference must be pending and unobserved");
		control.Apply(&native);
		check(!native && control.GetStatus().applied && !control.GetStatus().pending, "default suppression was not applied");
		control.SetDisabled(true);
		control.Apply(&native);
		control.SetDisabled(false);
		check(!native && control.GetStatus().pending, "request wrote native state before input owner");
		control.Apply(&native);
		check(native == initial, "repeated settings load destroyed restoration baseline");
		control.SetDisabled(true);
		control.Apply(&native);
		native = true;
		control.Observe(native);
		check(control.GetStatus().allowed == true, "external native change was not published");
		control.SetDisabled(true);
		control.Apply(&native);
		check(native, "repeated apply overwrote another writer");
		control.SetDisabled(false);
		control.Apply(&native);
		check(native, "release overwrote another writer");
		control.SetDisabled(true);
		control.Apply(&native);
		check(!native, "explicit off/on failed to reacquire suppression");
	}
	{
		Control control;
		bool native = true;
		control.SetDisabled(false);
		control.SetDisabled(true);
		control.SetDisabled(false);
		control.Apply(&native);
		check(native && !control.GetStatus().pending, "coalesced edits applied a stale request");
		native = false;
		control.SetDisabled(false);
		control.Apply(&native);
		check(!native, "unowned false preference changed manual INI opt-out");
	}
	{
		Control control;
		control.Apply(nullptr);
		check(!control.GetStatus().allowed && !control.GetStatus().applied && !control.GetStatus().pending, "missing setting falsely reported success");
		bool native = true;
		control.Apply(&native);
		check(!native && control.GetStatus().applied, "input owner did not recover newly available setting");
		bool replacement = false;
		control.SetDisabled(false);
		control.Apply(&replacement);
		check(!replacement && !native, "stale restoration touched a different setting");
	}
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
