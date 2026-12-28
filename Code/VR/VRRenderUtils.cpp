#include "StdAfx.h"
#include "VRRenderUtils.h"

#include "OpenXRRuntime.h"
#include "VRManager.h"
#include "VRRenderer.h"
#include "Shaders/generated/ShaderDrawTexturePS.h"
#include "Shaders/generated/ShaderFullScreenTriVS.h"
#include "Shaders/generated/ShaderScopePS.h"

namespace
{
	VRRenderUtils s_VRRenderUtils;
	struct ScopeConstants
	{
		Vec4 right, up, forward, pupil, rear;
		Vec4 captureRight, captureUp, captureForward;
	};
}

VRRenderUtils *gVRRenderUtils = &s_VRRenderUtils;

D3D10StateGuard::D3D10StateGuard(ID3D10Device* dvc)
{
	device = dvc;
	device->VSGetShader(vertexShader.ReleaseAndGetAddressOf());
	device->PSGetShader(pixelShader.ReleaseAndGetAddressOf());
	device->GSGetShader(geometryShader.GetAddressOf());
	device->PSGetShaderResources(0, 1, resource.GetAddressOf());
	device->PSGetSamplers(0, 1, sampler.GetAddressOf());
	device->OMGetBlendState(blend.GetAddressOf(), blendFactor, &sampleMask);
	device->IAGetInputLayout(inputLayout.ReleaseAndGetAddressOf());
	device->IAGetPrimitiveTopology(&topology);
	device->IAGetVertexBuffers(0, D3D10_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, vertexBuffers, strides, offsets);
	device->IAGetIndexBuffer(indexBuffer.ReleaseAndGetAddressOf(), &format, &offset);
	device->OMGetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT, renderTargets, depthStencil.GetAddressOf());
	device->RSGetState(rasterizerState.ReleaseAndGetAddressOf() );
	device->OMGetDepthStencilState(depthStencilState.ReleaseAndGetAddressOf(), &stencilRef);
	device->RSGetViewports(&numViewports, nullptr);
	device->RSGetViewports(&numViewports, viewports);
	device->VSGetConstantBuffers(0, 1, vsConstantBuffer.GetAddressOf());
	device->PSGetConstantBuffers(0, 1, psConstantBuffer.GetAddressOf());
}

D3D10StateGuard::~D3D10StateGuard()
{
	device->VSSetShader(vertexShader.Get());
	device->PSSetShader(pixelShader.Get());
	device->GSSetShader(geometryShader.Get());
	device->PSSetSamplers(0, 1, sampler.GetAddressOf());
	device->OMSetBlendState(blend.Get(), blendFactor, sampleMask);
	device->IASetInputLayout(inputLayout.Get());
	device->IASetPrimitiveTopology(topology );
	device->IASetVertexBuffers(0, D3D10_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT, vertexBuffers, strides, offsets);
	for (auto& vertexBuffer : vertexBuffers)
	{
		if (vertexBuffer)
			vertexBuffer->Release();
	}
	device->IASetIndexBuffer(indexBuffer.Get(), format, offset);
	device->OMSetRenderTargets(D3D10_SIMULTANEOUS_RENDER_TARGET_COUNT, renderTargets, depthStencil.Get());
	device->PSSetShaderResources(0, 1, resource.GetAddressOf());
	for (auto& renderTarget : renderTargets)
	{
		if (renderTarget) {
			renderTarget->Release();
		}
	}
	device->RSSetState(rasterizerState.Get());
	device->OMSetDepthStencilState(depthStencilState.Get(), stencilRef);
	device->RSSetViewports(numViewports, viewports);
	device->VSSetConstantBuffers(0, 1, vsConstantBuffer.GetAddressOf());
	device->PSSetConstantBuffers(0, 1, psConstantBuffer.GetAddressOf());
}

VRRenderUtils::~VRRenderUtils()
{
	Shutdown();
}

void VRRenderUtils::Init(ID3D10Device* device)
{
	m_device = device;
	CHECK_D3D10(m_device->CreateVertexShader(g_ShaderFullScreenTriVS, sizeof(g_ShaderFullScreenTriVS), m_fullScreenTriVertexShader.ReleaseAndGetAddressOf()));
	CHECK_D3D10(m_device->CreatePixelShader(g_ShaderDrawTexturePS, sizeof(g_ShaderDrawTexturePS), m_drawTexturePixelShader.ReleaseAndGetAddressOf()));
	CHECK_D3D10(m_device->CreatePixelShader(g_ShaderScopePS, sizeof(g_ShaderScopePS), m_scopeShader.ReleaseAndGetAddressOf()));
	D3D10_BUFFER_DESC buffer = {};
	buffer.ByteWidth = sizeof(ScopeConstants);
	buffer.BindFlags = D3D10_BIND_CONSTANT_BUFFER;
	CHECK_D3D10(m_device->CreateBuffer(&buffer, nullptr, m_scopeConstants.ReleaseAndGetAddressOf()));

	D3D10_SAMPLER_DESC sd;
	sd.Filter = D3D10_FILTER_MIN_MAG_MIP_POINT;
	sd.AddressU = D3D10_TEXTURE_ADDRESS_CLAMP;
	sd.AddressV = D3D10_TEXTURE_ADDRESS_CLAMP;
	sd.AddressW = D3D10_TEXTURE_ADDRESS_CLAMP;
	sd.MipLODBias = 0;
	sd.MaxAnisotropy = 1;
	sd.ComparisonFunc = D3D10_COMPARISON_ALWAYS;
	sd.MinLOD = 0;
	sd.MaxLOD = 0;
	CHECK_D3D10(m_device->CreateSamplerState(&sd, m_sampler.ReleaseAndGetAddressOf()));
	sd.Filter = D3D10_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	CHECK_D3D10(m_device->CreateSamplerState(&sd, m_scopeSampler.ReleaseAndGetAddressOf()));

	D3D10_RASTERIZER_DESC rd;
	rd.FillMode = D3D10_FILL_SOLID;
	rd.CullMode = D3D10_CULL_NONE;
	rd.FrontCounterClockwise = TRUE;
	rd.DepthBias = 0;
	rd.DepthBiasClamp = 0;
	rd.SlopeScaledDepthBias = 0;
	rd.DepthClipEnable = FALSE;
	rd.ScissorEnable = FALSE;
	rd.MultisampleEnable = FALSE;
	rd.AntialiasedLineEnable = FALSE;
	CHECK_D3D10(m_device->CreateRasterizerState(&rd, m_rasterizerState.ReleaseAndGetAddressOf()));

	D3D10_BLEND_DESC bd {};
	bd.AlphaToCoverageEnable = FALSE;
	bd.BlendEnable[0] = TRUE;
	bd.BlendOp = D3D10_BLEND_OP_ADD;
	bd.BlendOpAlpha = D3D10_BLEND_OP_ADD;
	bd.SrcBlend = D3D10_BLEND_INV_DEST_ALPHA;
	bd.DestBlend = D3D10_BLEND_DEST_ALPHA;
	bd.SrcBlendAlpha = D3D10_BLEND_ZERO;
	bd.DestBlendAlpha = D3D10_BLEND_ONE;
	bd.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_RED|D3D10_COLOR_WRITE_ENABLE_GREEN|D3D10_COLOR_WRITE_ENABLE_BLUE;
	CHECK_D3D10(m_device->CreateBlendState(&bd, m_srcAlphaBlend.ReleaseAndGetAddressOf()));
	bd.SrcBlend = D3D10_BLEND_ONE;
	bd.DestBlend = D3D10_BLEND_ZERO;
	CHECK_D3D10(m_device->CreateBlendState(&bd, m_NoBlend.ReleaseAndGetAddressOf()));

	D3D10_DEPTH_STENCIL_DESC dsd {};
	dsd.DepthEnable = FALSE;
	dsd.StencilEnable = FALSE;
	CHECK_D3D10(m_device->CreateDepthStencilState(&dsd, m_disableDepth.ReleaseAndGetAddressOf()));
	dsd.DepthEnable = TRUE;
	dsd.DepthFunc = D3D10_COMPARISON_LESS_EQUAL;
	dsd.DepthWriteMask = D3D10_DEPTH_WRITE_MASK_ZERO;
	CHECK_D3D10(m_device->CreateDepthStencilState(&dsd, m_readOnlyDepth.ReleaseAndGetAddressOf()));
}

void VRRenderUtils::Shutdown()
{
	m_scopeView.Reset();
	m_scopeTexture.Reset();
	m_scopeConstants.Reset();
	m_scopeShader.Reset();
	m_scopeSampler.Reset();
	m_disableDepth.Reset();
	m_readOnlyDepth.Reset();
	m_weaponDepthView.Reset();
	m_weaponDepth.Reset();
	m_srcAlphaBlend.Reset();
	m_NoBlend.Reset();
	m_rasterizerState.Reset();
	m_sampler.Reset();
	m_drawTexturePixelShader.Reset();
	m_fullScreenTriVertexShader.Reset();
	m_device.Reset();
}

ID3D10DepthStencilView* VRRenderUtils::CaptureWeaponDepth(ID3D10DepthStencilView* source, UINT width, UINT height)
{
	if (!source || !m_device)
		return nullptr;
	ComPtr<ID3D10Resource> resource;
	source->GetResource(resource.GetAddressOf());
	ComPtr<ID3D10Texture2D> texture;
	if (FAILED(resource.As(&texture)))
		return nullptr;
	D3D10_TEXTURE2D_DESC src, dst = {};
	texture->GetDesc(&src);
	if (src.Width != width || src.Height != height || src.MipLevels != 1 || src.ArraySize != 1)
		return nullptr;
	D3D10_DEPTH_STENCIL_VIEW_DESC view, previous = {};
	source->GetDesc(&view);
	if (m_weaponDepthView)
	{
		m_weaponDepthView->GetDesc(&previous);
		m_weaponDepth->GetDesc(&dst);
	}
	if (dst.Width != width || dst.Height != height || src.Format != dst.Format || view.Format != previous.Format
		|| src.SampleDesc.Count != dst.SampleDesc.Count || src.SampleDesc.Quality != dst.SampleDesc.Quality)
	{
		m_weaponDepthView.Reset();
		src.BindFlags = D3D10_BIND_DEPTH_STENCIL;
		src.MiscFlags = 0;
		CHECK_D3D10(m_device->CreateTexture2D(&src, nullptr, m_weaponDepth.ReleaseAndGetAddressOf()));
		if (!m_weaponDepth)
			return nullptr;
		CHECK_D3D10(m_device->CreateDepthStencilView(m_weaponDepth.Get(), &view, m_weaponDepthView.GetAddressOf()));
		if (!m_weaponDepthView)
			return nullptr;
	}
	// Keep the values, not just a reference to the engine's reusable depth buffer.
	// Both eyes can share the copy because each eye consumes it before the next pass.
	m_device->CopyResource(m_weaponDepth.Get(), texture.Get());
	return m_weaponDepthView.Get();
}

bool VRRenderUtils::CaptureScope(IDXGISwapChain* swapChain, const Vec2i& size)
{
	if (!swapChain || !m_device || !m_scopeShader || !m_scopeConstants || !m_scopeSampler)
		return false;
	ComPtr<ID3D10Texture2D> backbuffer;
	if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(backbuffer.GetAddressOf()))))
		return false;

	D3D10_TEXTURE2D_DESC src, dst = {};
	backbuffer->GetDesc(&src);
	if (size.x <= 0 || size.y <= 0 || UINT(size.x) > src.Width || UINT(size.y) > src.Height)
		return false;
	const bool full = UINT(size.x) == src.Width && UINT(size.y) == src.Height;
	if (!full && src.SampleDesc.Count > 1)
		return false;
	if (m_scopeTexture)
		m_scopeTexture->GetDesc(&dst);
	if (!m_scopeView || dst.Width != UINT(size.x) || dst.Height != UINT(size.y) || dst.Format != src.Format)
	{
		m_scopeView.Reset();
		dst = src;
		dst.Width = size.x;
		dst.Height = size.y;
		dst.SampleDesc.Count = 1;
		dst.SampleDesc.Quality = 0;
		dst.BindFlags = D3D10_BIND_SHADER_RESOURCE;
		dst.MiscFlags = 0;
		CHECK_D3D10(m_device->CreateTexture2D(&dst, nullptr, m_scopeTexture.ReleaseAndGetAddressOf()));
		if (!m_scopeTexture)
			return false;
		CHECK_D3D10(m_device->CreateShaderResourceView(m_scopeTexture.Get(), nullptr, m_scopeView.GetAddressOf()));
		if (!m_scopeView)
			return false;
		ICVar* shadowCache = gEnv->pConsole->GetCVar("e_gsm_cache");
		CryLogAlways("[ACOG] %s capture %ux%u from %ux%u, samples=%u, e_gsm_cache=%d",
			full ? "Full" : "Center", dst.Width, dst.Height, src.Width, src.Height,
			src.SampleDesc.Count, shadowCache ? shadowCache->GetIVal() : -1);
	}
	if (src.SampleDesc.Count > 1)
		m_device->ResolveSubresource(m_scopeTexture.Get(), 0, backbuffer.Get(), 0, src.Format);
	else if (full)
		m_device->CopyResource(m_scopeTexture.Get(), backbuffer.Get());
	else
	{
		const UINT x = (src.Width - dst.Width) / 2;
		const UINT y = (src.Height - dst.Height) / 2;
		const D3D10_BOX box = { x, y, 0, x + dst.Width, y + dst.Height, 1 };
		m_device->CopySubresourceRegion(m_scopeTexture.Get(), 0, 0, 0, 0, backbuffer.Get(), 0, &box);
	}
	return true;
}

void VRRenderUtils::DrawScope(ID3D10Texture2D* eyeTexture, const CCamera& eye, const ScopeProjection& scope, const Vec4& bounds)
{
	if (!eyeTexture || !m_scopeView || !m_fullScreenTriVertexShader || !m_NoBlend || !m_disableDepth || !m_rasterizerState)
		return;
	ComPtr<ID3D10RenderTargetView> target;
	if (FAILED(m_device->CreateRenderTargetView(eyeTexture, nullptr, target.GetAddressOf())))
		return;

	// Restrict composition to the projected aperture. Rebase the rays on
	// the rounded pixel rectangle so sampling is identical to a full-eye pass.
	D3D10_TEXTURE2D_DESC desc;
	eyeTexture->GetDesc(&desc);
	const int x = int(floorf(bounds.x * desc.Width)), y = int(floorf(bounds.y * desc.Height));
	const int w = int(ceilf(bounds.z * desc.Width)) - x, h = int(ceilf(bounds.w * desc.Height)) - y;
	if (w <= 0 || h <= 0)
		return;
	const Matrix34 localEye = scope.frame.GetInvertedFast() * eye.GetMatrix();
	const float eyeY = tanf(0.5f * eye.GetFov());
	const float eyeX = eyeY * eye.GetProjRatio();
	const Vec3 right = localEye.GetColumn0() * eyeX;
	const Vec3 up = localEye.GetColumn2() * eyeY;
	const Vec3 center = localEye.GetColumn1() + right * ((2.f * x + w) / desc.Width - 1.f)
		+ up * (1.f - (2.f * y + h) / desc.Height);
	const Matrix33 crop = Matrix33(scope.frame).GetTransposed() * Matrix33(scope.camera.GetMatrix());
	const float scopeY = tanf(0.5f * scope.camera.GetFov());
	const float scopeX = scopeY * scope.camera.GetProjRatio();
	ScopeConstants constants = {
		Vec4(right * (float(w) / desc.Width), ScopeProjection::Zoom),
		Vec4(up * (float(h) / desc.Height), 0.f),
		Vec4(center, ScopeProjection::Field),
		Vec4(localEye.GetTranslation(), scope.radius),
		Vec4(scope.rear, scope.rearRadius),
		Vec4(crop.GetColumn0() * (0.5f / scopeX), 0.f),
		Vec4(crop.GetColumn2() * (0.5f / scopeY), 0.f),
		Vec4(crop.GetColumn1(), 0.f)
	};
	m_device->UpdateSubresource(m_scopeConstants.Get(), 0, nullptr, &constants, 0, 0);

	D3D10StateGuard guard(m_device.Get());
	D3D10_VIEWPORT vp = { x, y, UINT(w), UINT(h), 0.f, 1.f };
	m_device->RSSetViewports(1, &vp);
	m_device->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
	m_device->OMSetBlendState(m_NoBlend.Get(), nullptr, 0xffffffff);
	m_device->OMSetDepthStencilState(m_disableDepth.Get(), 0);
	m_device->RSSetState(m_rasterizerState.Get());
	m_device->IASetInputLayout(nullptr);
	m_device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	m_device->VSSetShader(m_fullScreenTriVertexShader.Get());
	m_device->GSSetShader(nullptr);
	m_device->PSSetShader(m_scopeShader.Get());
	m_device->PSSetConstantBuffers(0, 1, m_scopeConstants.GetAddressOf());
	m_device->PSSetShaderResources(0, 1, m_scopeView.GetAddressOf());
	m_device->PSSetSamplers(0, 1, m_scopeSampler.GetAddressOf());
	m_device->Draw(3, 0);
}

void VRRenderUtils::CopyEyeToScreenMirror(ID3D10ShaderResourceView* eyeTexture, const RectF& bounds)
{
	if (eyeTexture == nullptr)
		return;

	D3D10StateGuard stateGuard(m_device.Get());

	// figure out aspect ratio correction
	Vec2i windowSize = gVRRenderer->GetWindowSize();
	float windowAspect = (float)windowSize.x / windowSize.y;
	Vec2i renderSize = gVR->GetRenderSize();
	Vec2 eyeContentSize (renderSize.x * bounds.w, renderSize.y * bounds.h);
	float vrAspect = eyeContentSize.x / eyeContentSize.y;
	float scale = vrAspect / windowAspect;
	Vec2 size;
	if (scale < 1.f)
	{
		// mirror view is wider than rendered eye
		size.x = 1.f;
		size.y = 1.f / scale;
	}
	else
	{
		// rendered eye is wider than mirror view
		size.x = scale;
		size.y = 1.f;
	}

	D3D10_VIEWPORT vp;
	vp.TopLeftX = (1.f - size.x / bounds.w - bounds.x) * .5f * renderSize.x;
	vp.TopLeftY = (1.f - size.y / bounds.h - bounds.y) * .5f * renderSize.y;
	vp.Width = size.x / bounds.w * renderSize.x;
	vp.Height = size.y / bounds.h * renderSize.y;
	vp.MinDepth = 0;
	vp.MaxDepth = 1;
	m_device->RSSetViewports(1, &vp);
	D3D10_RECT scissor;
	scissor.left = 0;
	scissor.top = 0;
	scissor.right = renderSize.x;
	scissor.bottom = renderSize.y;
	m_device->RSSetScissorRects(1, &scissor);

	m_device->OMSetBlendState(gXR->IsHudVisible() ? m_srcAlphaBlend.Get() : m_NoBlend.Get(), nullptr, 0xffffffff);
	m_device->OMSetDepthStencilState(m_disableDepth.Get(), 0);
	m_device->VSSetShader(m_fullScreenTriVertexShader.Get());
	m_device->PSSetShader(m_drawTexturePixelShader.Get());
	m_device->PSSetShaderResources(0, 1, &eyeTexture);
	m_device->PSSetSamplers(0, 1, m_sampler.GetAddressOf());
	m_device->IASetIndexBuffer(nullptr, DXGI_FORMAT_UNKNOWN, 0);
	m_device->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
	m_device->IASetInputLayout(nullptr);
	m_device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	m_device->RSSetState(m_rasterizerState.Get());

	m_device->Draw(3, 0);
}
