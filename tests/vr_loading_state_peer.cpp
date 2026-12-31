#include "Features/Upscaling/VRLoadingState.h"

bool BorrowLoadingOwnerFromPeer(UpscalingDetail::VRLoadingState& a_loading)
{
	const auto query = a_loading.LockForQuery();
	return !query.owns_lock();
}

UpscalingDetail::VRLoadingState* LoadingOwnerFromPeer()
{
	return &UpscalingDetail::GetVRLoadingState();
}
