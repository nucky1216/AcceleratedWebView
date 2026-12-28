// Custom streaming local media scheme (awvlocal://) with full HTTP 206 Partial Content
// Byte-Range support for smooth 4K H.264/MP4/WebM background video playback in CEF.

#pragma once

#include "include/cef_scheme.h"

#include <string>

/**
 * Registers the custom "awvlocal" scheme as standard, local, secure, CORS-enabled, and fetch-enabled
 * so pages loaded over http://, https://, file:///, or about:blank can smoothly stream local MP4/WebM
 * background videos via <video src="awvlocal://local/D:/Videos/bg.mp4" autoplay loop muted>.
 */
void RegisterAwvLocalCustomScheme(CefRawPtr<CefSchemeRegistrar> Registrar);

/**
 * Factory creating streaming CefResourceHandler instances for:
 *   - awvlocal://project/<relative/path>   (sandboxed inside UE ProjectDir)
 *   - awvlocal://local/<Drive>:/<abs/path> (absolute local Windows path, UTF-8 percent-encoded)
 */
class FAwvLocalSchemeHandlerFactory final : public CefSchemeHandlerFactory
{
public:
	explicit FAwvLocalSchemeHandlerFactory(std::wstring InProjectDir);

	virtual CefRefPtr<CefResourceHandler> Create(
		CefRefPtr<CefBrowser> Browser,
		CefRefPtr<CefFrame> Frame,
		const CefString& SchemeName,
		CefRefPtr<CefRequest> Request) override;

private:
	std::wstring ProjectDirNormalized;

	IMPLEMENT_REFCOUNTING(FAwvLocalSchemeHandlerFactory);
};
