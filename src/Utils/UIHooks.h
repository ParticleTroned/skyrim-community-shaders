#pragma once
namespace Util::UIHooks
{
	/** Install local ImGui animation hooks before drawing; transaction failure retains native widgets. */
	bool Install();
}
