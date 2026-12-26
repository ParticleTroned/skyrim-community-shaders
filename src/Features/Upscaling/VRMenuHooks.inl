namespace
{
	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawIndexed
	{
		static void Replay(ID3D11DeviceContext* a_context, const CSXAcceptedDrawAPI::Arguments& a_args)
		{
			func(a_context, a_args.indexCount, a_args.startIndex, a_args.baseVertex);
		}
		static void thunk(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation)
		{
			Upscaling::TryCaptureVRMenuPointerDraw(a_context, a_indexCount, 1,
				a_startIndexLocation, a_baseVertexLocation, 0, false);
			func(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation);
			CSX::Api::PublishAcceptedDraw(a_context,
				{ CSXAcceptedDrawAPI::Indexed, a_indexCount, 1, a_startIndexLocation, a_baseVertexLocation, 0 }, &Replay);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawIndexed",
				[&]() { return std::format("indexCount={},startIndex={},baseVertex={}", a_indexCount, a_startIndexLocation, a_baseVertexLocation); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11Draw
	{
		static void thunk(ID3D11DeviceContext* a_context, UINT a_vertexCount, UINT a_startVertexLocation)
		{
			func(a_context, a_vertexCount, a_startVertexLocation);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"Draw",
				[&]() { return std::format("vertexCount={},startVertex={}", a_vertexCount, a_startVertexLocation); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawIndexedInstanced
	{
		static void Replay(ID3D11DeviceContext* a_context, const CSXAcceptedDrawAPI::Arguments& a_args)
		{
			func(a_context, a_args.indexCount, a_args.instanceCount, a_args.startIndex, a_args.baseVertex, a_args.startInstance);
		}
		static void thunk(
			ID3D11DeviceContext* a_context,
			UINT a_indexCountPerInstance,
			UINT a_instanceCount,
			UINT a_startIndexLocation,
			INT a_baseVertexLocation,
			UINT a_startInstanceLocation)
		{
			Upscaling::TryCaptureVRMenuPointerDraw(a_context, a_indexCountPerInstance, a_instanceCount,
				a_startIndexLocation, a_baseVertexLocation, a_startInstanceLocation, true);
			func(
				a_context,
				a_indexCountPerInstance,
				a_instanceCount,
				a_startIndexLocation,
				a_baseVertexLocation,
				a_startInstanceLocation);
			CSX::Api::PublishAcceptedDraw(a_context,
				{ CSXAcceptedDrawAPI::IndexedInstanced, a_indexCountPerInstance, a_instanceCount,
					a_startIndexLocation, a_baseVertexLocation, a_startInstanceLocation },
				&Replay);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawIndexedInstanced",
				[&]() { return std::format(
							"indexCountPerInstance={},instanceCount={},startIndex={},baseVertex={},startInstance={}",
							a_indexCountPerInstance,
							a_instanceCount,
							a_startIndexLocation,
							a_baseVertexLocation,
							a_startInstanceLocation); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawInstanced
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			UINT a_vertexCountPerInstance,
			UINT a_instanceCount,
			UINT a_startVertexLocation,
			UINT a_startInstanceLocation)
		{
			func(a_context, a_vertexCountPerInstance, a_instanceCount, a_startVertexLocation, a_startInstanceLocation);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawInstanced",
				[&]() { return std::format(
							"vertexCountPerInstance={},instanceCount={},startVertex={},startInstance={}",
							a_vertexCountPerInstance,
							a_instanceCount,
							a_startVertexLocation,
							a_startInstanceLocation); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawAuto
	{
		static void thunk(ID3D11DeviceContext* a_context)
		{
			func(a_context);
			TraceVRMenuPresentationD3DDraw(a_context, "DrawAuto", []() { return std::string{}; });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawIndexedInstancedIndirect
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11Buffer* a_argumentBuffer, UINT a_alignedByteOffset)
		{
			func(a_context, a_argumentBuffer, a_alignedByteOffset);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawIndexedInstancedIndirect",
				[&]() { return std::format("argumentBuffer=0x{:X},offset={}", GetCOMIdentityAddress(a_argumentBuffer), a_alignedByteOffset); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawInstancedIndirect
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11Buffer* a_argumentBuffer, UINT a_alignedByteOffset)
		{
			func(a_context, a_argumentBuffer, a_alignedByteOffset);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawInstancedIndirect",
				[&]() { return std::format("argumentBuffer=0x{:X},offset={}", GetCOMIdentityAddress(a_argumentBuffer), a_alignedByteOffset); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <class Callback>
	void RunVRMenuPresentationTraceHookSafely(const char* a_context, Callback&& a_callback) noexcept;

	template <std::size_t Bank>
	struct VRMenuTraceD3D11PSSetShaderResources
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			UINT a_startSlot,
			UINT a_viewCount,
			ID3D11ShaderResourceView* const* a_srvs)
		{
			func(a_context, a_startSlot, a_viewCount, a_srvs);
			TrackVRMenuPresentationTracePSBindings(a_context, a_startSlot, a_viewCount, a_srvs);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11Dispatch
	{
		static void thunk(ID3D11DeviceContext* a_context, UINT a_x, UINT a_y, UINT a_z)
		{
			func(a_context, a_x, a_y, a_z);
			RunVRMenuPresentationTraceHookSafely("while tracing Dispatch", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"Dispatch",
					"bound-uavs",
					"none",
					std::format("groups=[{},{},{}]", a_x, a_y, a_z));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DispatchIndirect
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Buffer* a_argumentBuffer,
			UINT a_alignedByteOffset)
		{
			func(a_context, a_argumentBuffer, a_alignedByteOffset);
			RunVRMenuPresentationTraceHookSafely("while tracing DispatchIndirect", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"DispatchIndirect",
					"bound-uavs",
					DescribeVRMenuPresentationTraceResource(a_argumentBuffer),
					std::format("offset={}", a_alignedByteOffset));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <class Callback>
	void RunVRMenuPresentationTraceHookSafely(const char* a_context, Callback&& a_callback) noexcept
	{
		// D3D detours installed while Debug is active cannot be removed safely.
		// Keep their post-Debug Info path to one mode check and the original call.
		if (!IsVRMenuPresentationTraceActive())
			return;

		try {
			a_callback();
		} catch (const std::exception& e) {
			ReportVRMenuPresentationTraceFault(a_context, e.what());
		} catch (...) {
			ReportVRMenuPresentationTraceFault(a_context);
		}
	}

	template <std::size_t Bank>
	struct VRMenuTraceD3D11CopySubresourceRegion
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Resource* a_destination,
			UINT a_destinationSubresource,
			UINT a_destinationX,
			UINT a_destinationY,
			UINT a_destinationZ,
			ID3D11Resource* a_source,
			UINT a_sourceSubresource,
			const D3D11_BOX* a_sourceBox)
		{
			func(
				a_context,
				a_destination,
				a_destinationSubresource,
				a_destinationX,
				a_destinationY,
				a_destinationZ,
				a_source,
				a_sourceSubresource,
				a_sourceBox);
			RunVRMenuPresentationTraceHookSafely("while tracing CopySubresourceRegion", [&]() {
				const bool fullResource = IsFullVRMenuPresentationTraceCopy(
					a_destination,
					a_destinationSubresource,
					a_destinationX,
					a_destinationY,
					a_destinationZ,
					a_source,
					a_sourceSubresource,
					a_sourceBox);
				const std::string box = a_sourceBox ?
				                            std::format(
												"[{},{},{} -> {},{},{}]",
												a_sourceBox->left,
												a_sourceBox->top,
												a_sourceBox->front,
												a_sourceBox->right,
												a_sourceBox->bottom,
												a_sourceBox->back) :
				                            "full";
				RecordVRMenuPresentationTraceResourceTransfer(
					a_context,
					"CopySubresourceRegion",
					VRMenuPresentationTraceResourceOperation::Copy,
					a_destination,
					a_source,
					fullResource,
					std::format(
						"dstSubresource={} dstOffset=[{},{},{}] srcSubresource={} srcBox={}",
						a_destinationSubresource,
						a_destinationX,
						a_destinationY,
						a_destinationZ,
						a_sourceSubresource,
						box));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11CopyResource
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11Resource* a_destination, ID3D11Resource* a_source)
		{
			func(a_context, a_destination, a_source);
			RunVRMenuPresentationTraceHookSafely("while tracing CopyResource", [&]() {
				RecordVRMenuPresentationTraceResourceTransfer(
					a_context,
					"CopyResource",
					VRMenuPresentationTraceResourceOperation::Copy,
					a_destination,
					a_source,
					true,
					"full");
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11UpdateSubresource
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Resource* a_destination,
			UINT a_destinationSubresource,
			const D3D11_BOX* a_destinationBox,
			const void* a_sourceData,
			UINT a_sourceRowPitch,
			UINT a_sourceDepthPitch)
		{
			func(
				a_context,
				a_destination,
				a_destinationSubresource,
				a_destinationBox,
				a_sourceData,
				a_sourceRowPitch,
				a_sourceDepthPitch);
			RunVRMenuPresentationTraceHookSafely("while tracing UpdateSubresource", [&]() {
				RecordVRMenuPresentationTraceResourceTransfer(
					a_context,
					"UpdateSubresource",
					VRMenuPresentationTraceResourceOperation::Update,
					a_destination,
					nullptr,
					IsFullVRMenuPresentationTraceUpdate(
						a_destination,
						a_destinationSubresource,
						a_destinationBox),
					std::format(
						"subresource={} hasBox={} rowPitch={} depthPitch={}",
						a_destinationSubresource,
						a_destinationBox != nullptr,
						a_sourceRowPitch,
						a_sourceDepthPitch));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ClearRenderTargetView
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11RenderTargetView* a_rtv, const FLOAT a_color[4])
		{
			func(a_context, a_rtv, a_color);
			RunVRMenuPresentationTraceHookSafely("while tracing ClearRenderTargetView", [&]() {
				RecordVRMenuPresentationTraceColorClear(a_context, a_rtv, a_color);
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11CopyStructureCount
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Buffer* a_destination,
			UINT a_destinationOffset,
			ID3D11UnorderedAccessView* a_source)
		{
			func(a_context, a_destination, a_destinationOffset, a_source);
			RunVRMenuPresentationTraceHookSafely("while tracing CopyStructureCount", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"CopyStructureCount",
					DescribeVRMenuPresentationTraceResource(a_destination),
					DescribeVRMenuPresentationTraceView(a_source),
					std::format("destinationOffset={}", a_destinationOffset));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ClearUnorderedAccessViewUint
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11UnorderedAccessView* a_uav,
			const UINT a_values[4])
		{
			func(a_context, a_uav, a_values);
			RunVRMenuPresentationTraceHookSafely("while tracing ClearUnorderedAccessViewUint", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"ClearUnorderedAccessViewUint",
					DescribeVRMenuPresentationTraceView(a_uav),
					"none",
					std::format(
						"values=[{},{},{},{}]",
						a_values ? a_values[0] : 0u,
						a_values ? a_values[1] : 0u,
						a_values ? a_values[2] : 0u,
						a_values ? a_values[3] : 0u));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ClearUnorderedAccessViewFloat
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11UnorderedAccessView* a_uav,
			const FLOAT a_values[4])
		{
			func(a_context, a_uav, a_values);
			RunVRMenuPresentationTraceHookSafely("while tracing ClearUnorderedAccessViewFloat", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"ClearUnorderedAccessViewFloat",
					DescribeVRMenuPresentationTraceView(a_uav),
					"none",
					std::format(
						"values=[{:.6f},{:.6f},{:.6f},{:.6f}]",
						a_values ? a_values[0] : 0.0f,
						a_values ? a_values[1] : 0.0f,
						a_values ? a_values[2] : 0.0f,
						a_values ? a_values[3] : 0.0f));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ClearDepthStencilView
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11DepthStencilView* a_dsv,
			UINT a_clearFlags,
			FLOAT a_depth,
			UINT8 a_stencil)
		{
			func(a_context, a_dsv, a_clearFlags, a_depth, a_stencil);
			RunVRMenuPresentationTraceHookSafely("while tracing ClearDepthStencilView", [&]() {
				RecordVRMenuPresentationTraceDepthClear(a_context, a_dsv, a_clearFlags, a_depth, a_stencil);
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ResolveSubresource
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Resource* a_destination,
			UINT a_destinationSubresource,
			ID3D11Resource* a_source,
			UINT a_sourceSubresource,
			DXGI_FORMAT a_format)
		{
			func(a_context, a_destination, a_destinationSubresource, a_source, a_sourceSubresource, a_format);
			RunVRMenuPresentationTraceHookSafely("while tracing ResolveSubresource", [&]() {
				RecordVRMenuPresentationTraceResourceTransfer(
					a_context,
					"ResolveSubresource",
					VRMenuPresentationTraceResourceOperation::Resolve,
					a_destination,
					a_source,
					IsFullVRMenuPresentationTraceResolve(
						a_destination,
						a_destinationSubresource,
						a_source,
						a_sourceSubresource),
					std::format(
						"dstSubresource={} srcSubresource={} format={}",
						a_destinationSubresource,
						a_sourceSubresource,
						static_cast<uint32_t>(a_format)));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11GenerateMips
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11ShaderResourceView* a_srv)
		{
			func(a_context, a_srv);
			RunVRMenuPresentationTraceHookSafely("while tracing GenerateMips", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"GenerateMips",
					DescribeVRMenuPresentationTraceView(a_srv),
					"none",
					"full-mip-chain");
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ExecuteCommandList
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11CommandList* a_commandList,
			BOOL a_restoreContextState)
		{
			func(a_context, a_commandList, a_restoreContextState);
			RunVRMenuPresentationTraceHookSafely("while tracing ExecuteCommandList", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"ExecuteCommandList",
					std::format("commandList=0x{:X}", GetCOMIdentityAddress(a_commandList)),
					"none",
					std::format("restoreContextState={}", a_restoreContextState != FALSE));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11FinishCommandList
	{
		static HRESULT thunk(
			ID3D11DeviceContext* a_context,
			BOOL a_restoreDeferredContextState,
			ID3D11CommandList** a_commandList)
		{
			const HRESULT result = func(a_context, a_restoreDeferredContextState, a_commandList);
			RunVRMenuPresentationTraceHookSafely("while tracing FinishCommandList", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"FinishCommandList",
					a_commandList && *a_commandList ?
						std::format("commandList=0x{:X}", GetCOMIdentityAddress(*a_commandList)) :
						"commandList=null",
					"none",
					std::format(
						"restoreDeferredContextState={},result=0x{:X}",
						a_restoreDeferredContextState != FALSE,
						static_cast<uint32_t>(result)));
			});
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	enum class VRMenuPresentationTraceD3DHookMethod : std::size_t
	{
		PSSetShaderResources,
		DrawIndexed,
		Draw,
		DrawIndexedInstanced,
		DrawInstanced,
		DrawAuto,
		DrawIndexedInstancedIndirect,
		DrawInstancedIndirect,
		Dispatch,
		DispatchIndirect,
		CopySubresourceRegion,
		CopyResource,
		UpdateSubresource,
		CopyStructureCount,
		ClearRenderTargetView,
		ClearUnorderedAccessViewUint,
		ClearUnorderedAccessViewFloat,
		ClearDepthStencilView,
		GenerateMips,
		ResolveSubresource,
		ExecuteCommandList,
		FinishCommandList,
		Count
	};
	static_assert(
		static_cast<std::size_t>(VRMenuPresentationTraceD3DHookMethod::Count) ==
		kVRMenuPresentationTraceD3DHookMethodCount);

	constexpr std::array<std::size_t, kVRMenuPresentationTraceD3DHookMethodCount>
		kVRMenuPresentationTraceD3DHookSlots{
			8u, 12u, 13u, 20u, 21u, 38u, 39u, 40u, 41u, 42u, 46u, 47u, 48u, 49u, 50u, 51u, 52u, 53u, 54u, 57u, 58u, 114u
		};
	constexpr std::array<VRMenuPresentationTraceD3DHookMethod, 7> kVRMenuPresentationTraceD3DDrawMethods{
		VRMenuPresentationTraceD3DHookMethod::DrawIndexed,
		VRMenuPresentationTraceD3DHookMethod::Draw,
		VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstanced,
		VRMenuPresentationTraceD3DHookMethod::DrawInstanced,
		VRMenuPresentationTraceD3DHookMethod::DrawAuto,
		VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstancedIndirect,
		VRMenuPresentationTraceD3DHookMethod::DrawInstancedIndirect
	};
	std::mutex g_vrMenuPresentationTraceD3DHookInstallMutex;
	std::array<
		std::array<std::uintptr_t, kVRMenuPresentationTraceD3DHookBankCount>,
		kVRMenuPresentationTraceD3DHookMethodCount>
		g_vrMenuPresentationTraceD3DHookTargets{};
	std::array<std::size_t, kVRMenuPresentationTraceD3DHookMethodCount>
		g_vrMenuPresentationTraceD3DHookTargetCounts{};
	std::size_t g_vrMenuPresentationTraceD3DHookBanksUsed = 0;
	struct VRMenuTraceD3D11CreateDeferredContext
	{
		static HRESULT thunk(
			ID3D11Device* a_device,
			UINT a_contextFlags,
			ID3D11DeviceContext** a_deferredContext)
		{
			const HRESULT result = func(a_device, a_contextFlags, a_deferredContext);
			if (SUCCEEDED(result) && a_deferredContext && *a_deferredContext) {
				try {
#ifdef DEVBENCH_BRIDGE_ENABLED
					Upscaling::InstallVRMenuPresentationTraceD3DHooks(*a_deferredContext);
#endif
				} catch (const std::exception& e) {
					ReportVRMenuPresentationTraceFault("while covering a created deferred context", e.what());
				} catch (...) {
					ReportVRMenuPresentationTraceFault("while covering a created deferred context");
				}
			}
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct VRMenuPresentationTraceD3DHookPendingRegistration
	{
		std::array<std::uintptr_t, kVRMenuPresentationTraceD3DHookMethodCount> targets{};
		std::array<bool, kVRMenuPresentationTraceD3DHookMethodCount> queued{};
	};

	bool IsVRMenuPresentationTraceD3DHookTargetCovered(
		VRMenuPresentationTraceD3DHookMethod a_method,
		std::uintptr_t a_target)
	{
		if (!a_target)
			return false;
		const auto method = static_cast<std::size_t>(a_method);
		const auto begin = g_vrMenuPresentationTraceD3DHookTargets[method].begin();
		const auto end = begin + g_vrMenuPresentationTraceD3DHookTargetCounts[method];
		return std::find(begin, end, a_target) != end;
	}

	bool IsVRMenuPresentationTraceD3DContextDrawCoverageCompleteUnlocked(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return false;
		auto* vtable = *reinterpret_cast<std::uintptr_t**>(a_context);
		if (!vtable)
			return false;

		return std::all_of(
			kVRMenuPresentationTraceD3DDrawMethods.begin(),
			kVRMenuPresentationTraceD3DDrawMethods.end(),
			[&](VRMenuPresentationTraceD3DHookMethod a_method) {
				const auto method = static_cast<std::size_t>(a_method);
				return IsVRMenuPresentationTraceD3DHookTargetCovered(
					a_method,
					vtable[kVRMenuPresentationTraceD3DHookSlots[method]]);
			});
	}

	bool IsVRMenuPresentationTraceD3DContextHookCoverageCompleteUnlocked(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return false;
		auto* vtable = *reinterpret_cast<std::uintptr_t**>(a_context);
		if (!vtable)
			return false;

		for (std::size_t method = 0; method < kVRMenuPresentationTraceD3DHookMethodCount; ++method) {
			if (!IsVRMenuPresentationTraceD3DHookTargetCovered(
					static_cast<VRMenuPresentationTraceD3DHookMethod>(method),
					vtable[kVRMenuPresentationTraceD3DHookSlots[method]])) {
				return false;
			}
		}
		return true;
	}

	bool IsVRMenuPresentationTraceD3DContextDrawCoverageComplete(ID3D11DeviceContext* a_context)
	{
		std::scoped_lock lock(g_vrMenuPresentationTraceD3DHookInstallMutex);
		return IsVRMenuPresentationTraceD3DContextDrawCoverageCompleteUnlocked(a_context);
	}

	template <std::size_t Index, VRMenuPresentationTraceD3DHookMethod Method, class Hook>
	struct VRMenuPresentationTraceD3DHookRegistration
	{
		static LONG Queue(
			ID3D11DeviceContext* a_context,
			VRMenuPresentationTraceD3DHookPendingRegistration& a_pending)
		{
			auto vtable = *reinterpret_cast<std::uintptr_t**>(a_context);
			const auto method = static_cast<std::size_t>(Method);
			const auto target = vtable[Index];
			a_pending.targets[method] = target;
			if (IsVRMenuPresentationTraceD3DHookTargetCovered(Method, target))
				return NO_ERROR;

			Hook::func = target;
			const LONG result = DetourAttach(
				reinterpret_cast<PVOID*>(&Hook::func),
				reinterpret_cast<PVOID>(Hook::thunk));
			a_pending.queued[method] = result == NO_ERROR;
			return result;
		}
	};

	template <class... Registrations>
	LONG QueueVRMenuPresentationTraceD3DHooks(
		ID3D11DeviceContext* a_context,
		VRMenuPresentationTraceD3DHookPendingRegistration& a_pending)
	{
		LONG result = NO_ERROR;
		((result = result == NO_ERROR ? Registrations::Queue(a_context, a_pending) : result), ...);
		return result;
	}

	template <std::size_t Bank>
	LONG QueueVRMenuPresentationTraceD3DHookBank(
		ID3D11DeviceContext* a_context,
		VRMenuPresentationTraceD3DHookPendingRegistration& a_pending,
		bool a_indexedOnly)
	{
		if (a_indexedOnly) {
			return QueueVRMenuPresentationTraceD3DHooks<
				VRMenuPresentationTraceD3DHookRegistration<12, VRMenuPresentationTraceD3DHookMethod::DrawIndexed, VRMenuTraceD3D11DrawIndexed<Bank>>,
				VRMenuPresentationTraceD3DHookRegistration<20, VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstanced, VRMenuTraceD3D11DrawIndexedInstanced<Bank>>>(a_context, a_pending);
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		return QueueVRMenuPresentationTraceD3DHooks<
			VRMenuPresentationTraceD3DHookRegistration<8, VRMenuPresentationTraceD3DHookMethod::PSSetShaderResources, VRMenuTraceD3D11PSSetShaderResources<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<12, VRMenuPresentationTraceD3DHookMethod::DrawIndexed, VRMenuTraceD3D11DrawIndexed<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<13, VRMenuPresentationTraceD3DHookMethod::Draw, VRMenuTraceD3D11Draw<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<20, VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstanced, VRMenuTraceD3D11DrawIndexedInstanced<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<21, VRMenuPresentationTraceD3DHookMethod::DrawInstanced, VRMenuTraceD3D11DrawInstanced<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<38, VRMenuPresentationTraceD3DHookMethod::DrawAuto, VRMenuTraceD3D11DrawAuto<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<39, VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstancedIndirect, VRMenuTraceD3D11DrawIndexedInstancedIndirect<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<40, VRMenuPresentationTraceD3DHookMethod::DrawInstancedIndirect, VRMenuTraceD3D11DrawInstancedIndirect<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<41, VRMenuPresentationTraceD3DHookMethod::Dispatch, VRMenuTraceD3D11Dispatch<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<42, VRMenuPresentationTraceD3DHookMethod::DispatchIndirect, VRMenuTraceD3D11DispatchIndirect<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<46, VRMenuPresentationTraceD3DHookMethod::CopySubresourceRegion, VRMenuTraceD3D11CopySubresourceRegion<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<47, VRMenuPresentationTraceD3DHookMethod::CopyResource, VRMenuTraceD3D11CopyResource<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<48, VRMenuPresentationTraceD3DHookMethod::UpdateSubresource, VRMenuTraceD3D11UpdateSubresource<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<49, VRMenuPresentationTraceD3DHookMethod::CopyStructureCount, VRMenuTraceD3D11CopyStructureCount<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<50, VRMenuPresentationTraceD3DHookMethod::ClearRenderTargetView, VRMenuTraceD3D11ClearRenderTargetView<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<51, VRMenuPresentationTraceD3DHookMethod::ClearUnorderedAccessViewUint, VRMenuTraceD3D11ClearUnorderedAccessViewUint<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<52, VRMenuPresentationTraceD3DHookMethod::ClearUnorderedAccessViewFloat, VRMenuTraceD3D11ClearUnorderedAccessViewFloat<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<53, VRMenuPresentationTraceD3DHookMethod::ClearDepthStencilView, VRMenuTraceD3D11ClearDepthStencilView<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<54, VRMenuPresentationTraceD3DHookMethod::GenerateMips, VRMenuTraceD3D11GenerateMips<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<57, VRMenuPresentationTraceD3DHookMethod::ResolveSubresource, VRMenuTraceD3D11ResolveSubresource<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<58, VRMenuPresentationTraceD3DHookMethod::ExecuteCommandList, VRMenuTraceD3D11ExecuteCommandList<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<114, VRMenuPresentationTraceD3DHookMethod::FinishCommandList, VRMenuTraceD3D11FinishCommandList<Bank>>>(
			a_context,
			a_pending);
#else
		return ERROR_NOT_SUPPORTED;
#endif
	}

	LONG QueueVRMenuPresentationTraceD3DHookBank(
		std::size_t a_bank,
		ID3D11DeviceContext* a_context,
		VRMenuPresentationTraceD3DHookPendingRegistration& a_pending,
		bool a_indexedOnly = false)
	{
		switch (a_bank) {
		case 0:
			return QueueVRMenuPresentationTraceD3DHookBank<0>(a_context, a_pending, a_indexedOnly);
		case 1:
			return QueueVRMenuPresentationTraceD3DHookBank<1>(a_context, a_pending, a_indexedOnly);
		case 2:
			return QueueVRMenuPresentationTraceD3DHookBank<2>(a_context, a_pending, a_indexedOnly);
		case 3:
			return QueueVRMenuPresentationTraceD3DHookBank<3>(a_context, a_pending, a_indexedOnly);
		case 4:
			return QueueVRMenuPresentationTraceD3DHookBank<4>(a_context, a_pending, a_indexedOnly);
		case 5:
			return QueueVRMenuPresentationTraceD3DHookBank<5>(a_context, a_pending, a_indexedOnly);
		case 6:
			return QueueVRMenuPresentationTraceD3DHookBank<6>(a_context, a_pending, a_indexedOnly);
		case 7:
			return QueueVRMenuPresentationTraceD3DHookBank<7>(a_context, a_pending, a_indexedOnly);
		default:
			return ERROR_NOT_ENOUGH_MEMORY;
		}
	}

	std::size_t RecordVRMenuPresentationTraceD3DHookBank(const VRMenuPresentationTraceD3DHookPendingRegistration& a_pending)
	{
		for (std::size_t method = 0; method < a_pending.queued.size(); ++method) {
			if (!a_pending.queued[method])
				continue;
			auto& count = g_vrMenuPresentationTraceD3DHookTargetCounts[method];
			g_vrMenuPresentationTraceD3DHookTargets[method][count++] = a_pending.targets[method];
		}
		return g_vrMenuPresentationTraceD3DHookBanksUsed++;
	}
}
