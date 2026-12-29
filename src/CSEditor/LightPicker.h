#pragma once

#include "RE/B/BSCoreTypes.h"      // RE::FormID
#include "RE/B/BSPointerHandle.h"  // RE::ObjectRefHandle
#include "Utils/Input.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace RE
{
	class TESBoundObject;
	class TESObjectREFR;
}

/** @brief Resolves a world reference selected through the VR wand that issued the click. */
struct LightPicker
{
	/** @brief Stable identity and metadata for a picked reference. */
	struct PickedMesh
	{
		RE::ObjectRefHandle refrHandle;
		RE::FormID baseFormId = 0;
		RE::FormID baseLocalFormId = 0;
		std::string editorId;
		std::string modelPath;
		std::string sourcePlugin;
		std::string refFormEntry;
		bool valid = false;
	};

	/** @brief Enters pick mode and clears any previous result. */
	void BeginPick();
	/** @brief Leaves pick mode without producing a result. */
	void Cancel();
	[[nodiscard]] bool IsPicking() const { return picking; }

	/** @brief Updates hover state, handles cancellation, and stores a successful world click. */
	void Update();

	/** @brief Returns and clears the last successful pick. */
	[[nodiscard]] PickedMesh TakeResult();

	/** @brief Formats a reference for a Light Placer filter list, or returns an empty string. */
	static std::string FormatRefFormEntry(RE::TESObjectREFR* refr);

	/** @brief Formats a plugin-local FormID and defining plugin for a Light Placer filter list. */
	static std::string FormatFormEntry(RE::FormID localFormId, std::string_view ownerPlugin);

private:
	enum class PointerSource : std::uint8_t
	{
		kUnavailable,
		kVRLeftController,
		kVRRightController
	};

	/** @brief Returns a source only when the overlay pointer has a demonstrable world mapping. */
	static PointerSource GetPointerSource();
	/** @brief Maps one logical VR controller to its physical crosshair target. */
	static PointerSource GetVRPointerSource(InputDeviceType controller);
	/** @brief Resolves a physical VR controller's engine-owned crosshair target. */
	static PickedMesh ResolveVRCollisionTarget(PointerSource source);
	/** @brief Copies reference metadata while the caller retains the reference through a smart pointer. */
	static void PopulateFromRef(PickedMesh& out, RE::TESObjectREFR* refr, RE::TESBoundObject* baseObj);

	void InvalidateHover();

	bool picking = false;
	PickedMesh result;
	PickedMesh hoverMesh;
	PointerSource hoverPointerSource = PointerSource::kUnavailable;
	double lastHoverTime = 0.0;
};
