// Custom streaming local media scheme (awvlocal://) with full HTTP 206 Partial Content
// Byte-Range support for smooth 4K H.264/MP4/WebM background video playback in CEF.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "HostLocalScheme.h"

#include "include/cef_parser.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace
{
	std::string ToLowerAscii(std::string S)
	{
		for (char& C : S)
		{
			C = static_cast<char>(std::tolower(static_cast<unsigned char>(C)));
		}
		return S;
	}

	std::string UrlDecodeUtf8(const std::string& Input)
	{
		std::string Out;
		Out.reserve(Input.size());
		auto HexVal = [](char C) -> int
		{
			if (C >= '0' && C <= '9') return C - '0';
			if (C >= 'a' && C <= 'f') return 10 + (C - 'a');
			if (C >= 'A' && C <= 'F') return 10 + (C - 'A');
			return -1;
		};

		for (size_t i = 0; i < Input.size(); ++i)
		{
			if (Input[i] == '%' && i + 2 < Input.size())
			{
				const int Hi = HexVal(Input[i + 1]);
				const int Lo = HexVal(Input[i + 2]);
				if (Hi >= 0 && Lo >= 0)
				{
					Out.push_back(static_cast<char>((Hi << 4) | Lo));
					i += 2;
					continue;
				}
			}
			Out.push_back(Input[i]);
		}
		return Out;
	}

	std::wstring Utf8ToWide(const std::string& Utf8)
	{
		if (Utf8.empty())
		{
			return std::wstring();
		}
		const int Needed = MultiByteToWideChar(CP_UTF8, 0, Utf8.data(), static_cast<int>(Utf8.size()), nullptr, 0);
		if (Needed <= 0)
		{
			return std::wstring();
		}
		std::wstring Out(static_cast<size_t>(Needed), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, Utf8.data(), static_cast<int>(Utf8.size()), Out.data(), Needed);
		return Out;
	}

	std::wstring GetFullNormalizedPath(const std::wstring& RawPath)
	{
		if (RawPath.empty())
		{
			return std::wstring();
		}
		DWORD Needed = GetFullPathNameW(RawPath.c_str(), 0, nullptr, nullptr);
		if (Needed == 0)
		{
			return std::wstring();
		}
		std::wstring Buf(Needed, L'\0');
		DWORD Written = GetFullPathNameW(RawPath.c_str(), Needed, Buf.data(), nullptr);
		if (Written == 0)
		{
			return std::wstring();
		}
		Buf.resize(Written);
		return Buf;
	}

	bool StartsWithPathPrefixNoCase(const std::wstring& Path, const std::wstring& Prefix)
	{
		if (Prefix.empty() || Path.size() < Prefix.size())
		{
			return false;
		}
		if (_wcsnicmp(Path.c_str(), Prefix.c_str(), Prefix.size()) != 0)
		{
			return false;
		}
		if (Path.size() == Prefix.size())
		{
			return true;
		}
		const wchar_t Next = Path[Prefix.size()];
		const wchar_t Prev = Prefix.back();
		return Prev == L'\\' || Prev == L'/' || Next == L'\\' || Next == L'/';
	}

	std::string GuessMimeType(const std::wstring& FilePath)
	{
		const size_t Dot = FilePath.find_last_of(L'.');
		if (Dot == std::wstring::npos)
		{
			return "application/octet-stream";
		}

		std::string Ext;
		for (size_t i = Dot + 1; i < FilePath.size(); ++i)
		{
			const wchar_t W = FilePath[i];
			if (W < 128)
			{
				Ext.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(W))));
			}
		}

		if (Ext == "mp4" || Ext == "m4v")  return "video/mp4";
		if (Ext == "webm")                 return "video/webm";
		if (Ext == "mov")                  return "video/quicktime";
		if (Ext == "mkv")                  return "video/x-matroska";
		if (Ext == "ogv")                  return "video/ogg";
		if (Ext == "ogg")                  return "audio/ogg";
		if (Ext == "mp3")                  return "audio/mpeg";
		if (Ext == "wav")                  return "audio/wav";
		if (Ext == "m4a" || Ext == "aac")  return "audio/mp4";
		if (Ext == "png")                  return "image/png";
		if (Ext == "jpg" || Ext == "jpeg") return "image/jpeg";
		if (Ext == "webp")                 return "image/webp";
		if (Ext == "gif")                  return "image/gif";
		if (Ext == "svg")                  return "image/svg+xml";
		if (Ext == "html" || Ext == "htm") return "text/html; charset=utf-8";
		if (Ext == "js" || Ext == "mjs")   return "application/javascript; charset=utf-8";
		if (Ext == "css")                  return "text/css; charset=utf-8";
		if (Ext == "json")                 return "application/json; charset=utf-8";
		if (Ext == "wasm")                 return "application/wasm";
		return "application/octet-stream";
	}

	bool ResolveAwvLocalUrlToDiskPath(
		const std::string& RawUrl,
		const std::wstring& ProjectDirNormalized,
		std::wstring& OutDiskPath)
	{
		CefURLParts Parts;
		if (!CefParseURL(RawUrl, Parts))
		{
			return false;
		}

		const std::string Host = ToLowerAscii(CefString(&Parts.host).ToString());
		std::string PathUtf8 = UrlDecodeUtf8(CefString(&Parts.path).ToString());

		// Strip leading '/' characters
		while (!PathUtf8.empty() && PathUtf8.front() == '/')
		{
			PathUtf8.erase(PathUtf8.begin());
		}

		std::wstring Candidate;
		if (Host == "project")
		{
			if (ProjectDirNormalized.empty() || PathUtf8.empty())
			{
				return false;
			}
			std::wstring RelWide = Utf8ToWide(PathUtf8);
			std::replace(RelWide.begin(), RelWide.end(), L'/', L'\\');
			std::wstring Combined = ProjectDirNormalized;
			if (!Combined.empty() && Combined.back() != L'\\')
			{
				Combined.push_back(L'\\');
			}
			Combined += RelWide;

			const std::wstring FullPath = GetFullNormalizedPath(Combined);
			// Strictly prevent directory traversal outside UE ProjectDir
			if (!StartsWithPathPrefixNoCase(FullPath, ProjectDirNormalized))
			{
				return false;
			}
			Candidate = FullPath;
		}
		else if (Host == "local" || Host.empty())
		{
			if (PathUtf8.size() < 3)
			{
				return false;
			}
			// Expect Windows drive path such as "D:/Videos/bg.mp4" or "D/Videos/bg.mp4"
			std::string WinPath = PathUtf8;
			if (std::isalpha(static_cast<unsigned char>(WinPath[0])) && WinPath[1] == '/')
			{
				WinPath.insert(WinPath.begin() + 1, ':');
			}
			if (!std::isalpha(static_cast<unsigned char>(WinPath[0])) || WinPath[1] != ':')
			{
				return false;
			}
			std::wstring Wide = Utf8ToWide(WinPath);
			std::replace(Wide.begin(), Wide.end(), L'/', L'\\');
			Candidate = GetFullNormalizedPath(Wide);
		}
		else if (Host.size() == 1 && std::isalpha(static_cast<unsigned char>(Host[0])))
		{
			// Shorthand awvlocal:///D:/Videos/bg.mp4 where Chromium parsed drive letter as host
			std::string WinPath;
			WinPath.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(Host[0]))));
			WinPath += ":/";
			WinPath += PathUtf8;
			std::wstring Wide = Utf8ToWide(WinPath);
			std::replace(Wide.begin(), Wide.end(), L'/', L'\\');
			Candidate = GetFullNormalizedPath(Wide);
		}
		else
		{
			return false;
		}

		if (Candidate.empty())
		{
			return false;
		}

		const DWORD Attrs = GetFileAttributesW(Candidate.c_str());
		if (Attrs == INVALID_FILE_ATTRIBUTES || (Attrs & FILE_ATTRIBUTE_DIRECTORY) != 0)
		{
			return false;
		}

		OutDiskPath = Candidate;
		return true;
	}

	enum class ERangeParseResult
	{
		None,
		Valid,
		Unsatisfiable
	};

	ERangeParseResult ParseByteRangeHeader(
		const std::string& HeaderVal,
		int64_t TotalFileSize,
		int64_t& OutStart,
		int64_t& OutEnd)
	{
		if (HeaderVal.empty())
		{
			return ERangeParseResult::None;
		}

		std::string S = HeaderVal;
		while (!S.empty() && std::isspace(static_cast<unsigned char>(S.front()))) S.erase(S.begin());
		while (!S.empty() && std::isspace(static_cast<unsigned char>(S.back()))) S.pop_back();

		const std::string Prefix = "bytes=";
		if (S.size() <= Prefix.size() || ToLowerAscii(S.substr(0, Prefix.size())) != Prefix)
		{
			return ERangeParseResult::None;
		}

		std::string Spec = S.substr(Prefix.size());
		// Only take the first range if multiple ranges are listed
		const size_t Comma = Spec.find(',');
		if (Comma != std::string::npos)
		{
			Spec = Spec.substr(0, Comma);
		}

		const size_t Dash = Spec.find('-');
		if (Dash == std::string::npos || TotalFileSize <= 0)
		{
			return ERangeParseResult::Unsatisfiable;
		}

		const std::string StartStr = Spec.substr(0, Dash);
		const std::string EndStr = Spec.substr(Dash + 1);
		if (StartStr.empty() && EndStr.empty())
		{
			return ERangeParseResult::Unsatisfiable;
		}

		auto ParseNonNegInt64 = [](const std::string& Str, int64_t& OutVal) -> bool
		{
			if (Str.empty()) return false;
			int64_t Val = 0;
			for (char C : Str)
			{
				if (C < '0' || C > '9') return false;
				if (Val > (INT64_MAX - 9) / 10) return false;
				Val = Val * 10 + (C - '0');
			}
			OutVal = Val;
			return true;
		};

		int64_t Start = 0;
		int64_t End = TotalFileSize - 1;
		if (StartStr.empty())
		{
			int64_t SuffixLen = 0;
			if (!ParseNonNegInt64(EndStr, SuffixLen) || SuffixLen <= 0)
			{
				return ERangeParseResult::Unsatisfiable;
			}
			Start = std::max<int64_t>(0, TotalFileSize - SuffixLen);
			End = TotalFileSize - 1;
		}
		else
		{
			if (!ParseNonNegInt64(StartStr, Start))
			{
				return ERangeParseResult::Unsatisfiable;
			}
			if (!EndStr.empty())
			{
				if (!ParseNonNegInt64(EndStr, End))
				{
					return ERangeParseResult::Unsatisfiable;
				}
			}
		}

		if (Start >= TotalFileSize || End < Start)
		{
			return ERangeParseResult::Unsatisfiable;
		}

		OutStart = Start;
		OutEnd = std::min<int64_t>(End, TotalFileSize - 1);
		return ERangeParseResult::Valid;
	}

	class FAwvLocalFileResourceHandler final : public CefResourceHandler
	{
	public:
		explicit FAwvLocalFileResourceHandler(std::wstring InProjectDir)
			: ProjectDirNormalized(std::move(InProjectDir))
		{
		}

		virtual ~FAwvLocalFileResourceHandler() override
		{
			CloseFileHandle();
		}

		virtual bool Open(CefRefPtr<CefRequest> Request, bool& HandleRequest, CefRefPtr<CefCallback> /*Callback*/) override
		{
			HandleRequest = true;
			if (!Request)
			{
				StatusCode = 400;
				StatusText = "Bad Request";
				return true;
			}

			const std::string Method = ToLowerAscii(Request->GetMethod().ToString());
			if (Method == "options")
			{
				StatusCode = 204;
				StatusText = "No Content";
				RemainingBytes = 0;
				return true;
			}

			std::wstring DiskPath;
			if (!ResolveAwvLocalUrlToDiskPath(Request->GetURL().ToString(), ProjectDirNormalized, DiskPath))
			{
				StatusCode = 404;
				StatusText = "Not Found";
				MimeType = "text/plain";
				RemainingBytes = 0;
				return true;
			}

			FileHandle = CreateFileW(
				DiskPath.c_str(),
				GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
				nullptr,
				OPEN_EXISTING,
				FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
				nullptr);

			if (FileHandle == INVALID_HANDLE_VALUE)
			{
				StatusCode = 403;
				StatusText = "Forbidden";
				MimeType = "text/plain";
				RemainingBytes = 0;
				return true;
			}

			LARGE_INTEGER SizeLi = {};
			if (!GetFileSizeEx(FileHandle, &SizeLi) || SizeLi.QuadPart < 0)
			{
				CloseFileHandle();
				StatusCode = 500;
				StatusText = "Internal Server Error";
				RemainingBytes = 0;
				return true;
			}

			TotalFileSize = SizeLi.QuadPart;
			MimeType = GuessMimeType(DiskPath);

			const std::string RangeHeader = Request->GetHeaderByName("Range").ToString();
			int64_t RStart = 0;
			int64_t REnd = TotalFileSize > 0 ? (TotalFileSize - 1) : 0;
			const ERangeParseResult RangeRes = ParseByteRangeHeader(RangeHeader, TotalFileSize, RStart, REnd);

			if (RangeRes == ERangeParseResult::Unsatisfiable)
			{
				CloseFileHandle();
				StatusCode = 416;
				StatusText = "Range Not Satisfiable";
				bIsRangeUnsatisfiable = true;
				RemainingBytes = 0;
				return true;
			}

			if (RangeRes == ERangeParseResult::Valid)
			{
				bIsPartialContent = true;
				RangeStart = RStart;
				RangeEnd = REnd;
				RemainingBytes = (RangeEnd - RangeStart) + 1;
				StatusCode = 206;
				StatusText = "Partial Content";

				LARGE_INTEGER MovePos = {};
				MovePos.QuadPart = RangeStart;
				SetFilePointerEx(FileHandle, MovePos, nullptr, FILE_BEGIN);
			}
			else
			{
				bIsPartialContent = false;
				RangeStart = 0;
				RangeEnd = TotalFileSize > 0 ? (TotalFileSize - 1) : 0;
				RemainingBytes = TotalFileSize;
				StatusCode = 200;
				StatusText = "OK";
			}

			if (Method == "head")
			{
				CloseFileHandle();
				bHeadOnly = true;
			}
			return true;
		}

		virtual void GetResponseHeaders(CefRefPtr<CefResponse> Response, int64_t& ResponseLength, CefString& /*RedirectUrl*/) override
		{
			if (!Response)
			{
				ResponseLength = 0;
				return;
			}

			Response->SetStatus(StatusCode);
			Response->SetStatusText(StatusText);
			if (!MimeType.empty())
			{
				Response->SetMimeType(MimeType);
			}

			Response->SetHeaderByName("Access-Control-Allow-Origin", "*", true);
			Response->SetHeaderByName("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS", true);
			Response->SetHeaderByName("Access-Control-Allow-Headers", "Range", true);
			Response->SetHeaderByName("Access-Control-Expose-Headers", "Content-Range, Content-Length, Accept-Ranges", true);
			Response->SetHeaderByName("Accept-Ranges", "bytes", true);

			if (bIsPartialContent)
			{
				const std::string ContentRange =
					"bytes " + std::to_string(RangeStart) + "-" + std::to_string(RangeEnd) + "/" + std::to_string(TotalFileSize);
				Response->SetHeaderByName("Content-Range", ContentRange, true);
				Response->SetHeaderByName("Content-Length", std::to_string(RemainingBytes), true);
				ResponseLength = bHeadOnly ? 0 : RemainingBytes;
			}
			else if (bIsRangeUnsatisfiable)
			{
				Response->SetHeaderByName("Content-Range", "bytes */" + std::to_string(TotalFileSize), true);
				ResponseLength = 0;
			}
			else if (StatusCode == 200)
			{
				Response->SetHeaderByName("Content-Length", std::to_string(TotalFileSize), true);
				ResponseLength = bHeadOnly ? 0 : RemainingBytes;
			}
			else
			{
				ResponseLength = 0;
			}
		}

		virtual bool Skip(int64_t BytesToSkip, int64_t& BytesSkipped, CefRefPtr<CefResourceSkipCallback> /*Callback*/) override
		{
			if (FileHandle == INVALID_HANDLE_VALUE || BytesToSkip <= 0 || RemainingBytes <= 0)
			{
				BytesSkipped = 0;
				return false;
			}

			const int64_t ToAdvance = std::min<int64_t>(BytesToSkip, RemainingBytes);
			LARGE_INTEGER Dist = {};
			Dist.QuadPart = ToAdvance;
			if (!SetFilePointerEx(FileHandle, Dist, nullptr, FILE_CURRENT))
			{
				BytesSkipped = -2;
				return false;
			}

			RemainingBytes -= ToAdvance;
			BytesSkipped = ToAdvance;
			return true;
		}

		virtual bool Read(void* DataOut, int BytesToRead, int& BytesRead, CefRefPtr<CefResourceReadCallback> /*Callback*/) override
		{
			if (FileHandle == INVALID_HANDLE_VALUE || bHeadOnly || RemainingBytes <= 0 || BytesToRead <= 0 || !DataOut)
			{
				BytesRead = 0;
				CloseFileHandle();
				return false;
			}

			const DWORD Chunk = static_cast<DWORD>(std::min<int64_t>(static_cast<int64_t>(BytesToRead), RemainingBytes));
			DWORD ActualRead = 0;
			if (!ReadFile(FileHandle, DataOut, Chunk, &ActualRead, nullptr))
			{
				BytesRead = -2;
				CloseFileHandle();
				return false;
			}

			if (ActualRead == 0)
			{
				BytesRead = 0;
				CloseFileHandle();
				return false;
			}

			RemainingBytes -= static_cast<int64_t>(ActualRead);
			BytesRead = static_cast<int>(ActualRead);
			if (RemainingBytes <= 0)
			{
				CloseFileHandle();
			}
			return true;
		}

		virtual void Cancel() override
		{
			CloseFileHandle();
		}

	private:
		void CloseFileHandle()
		{
			if (FileHandle != INVALID_HANDLE_VALUE)
			{
				CloseHandle(FileHandle);
				FileHandle = INVALID_HANDLE_VALUE;
			}
		}

	private:
		std::wstring ProjectDirNormalized;
		HANDLE FileHandle = INVALID_HANDLE_VALUE;
		int StatusCode = 404;
		std::string StatusText = "Not Found";
		std::string MimeType = "application/octet-stream";
		int64_t TotalFileSize = 0;
		int64_t RangeStart = 0;
		int64_t RangeEnd = 0;
		int64_t RemainingBytes = 0;
		bool bIsPartialContent = false;
		bool bIsRangeUnsatisfiable = false;
		bool bHeadOnly = false;

		IMPLEMENT_REFCOUNTING(FAwvLocalFileResourceHandler);
	};
}

void RegisterAwvLocalCustomScheme(CefRawPtr<CefSchemeRegistrar> Registrar)
{
	if (!Registrar)
	{
		return;
	}
	// Intentionally OMIT CEF_SCHEME_OPTION_LOCAL (which imposes file:// same-origin isolation
	// and blocks http:// / https:// / data: pages from accessing awvlocal:// videos).
	const int Options =
		CEF_SCHEME_OPTION_STANDARD |
		CEF_SCHEME_OPTION_SECURE |
		CEF_SCHEME_OPTION_CORS_ENABLED |
		CEF_SCHEME_OPTION_FETCH_ENABLED;
	Registrar->AddCustomScheme("awvlocal", Options);
}

FAwvLocalSchemeHandlerFactory::FAwvLocalSchemeHandlerFactory(std::wstring InProjectDir)
	: ProjectDirNormalized(GetFullNormalizedPath(InProjectDir))
{
}

CefRefPtr<CefResourceHandler> FAwvLocalSchemeHandlerFactory::Create(
	CefRefPtr<CefBrowser> /*Browser*/,
	CefRefPtr<CefFrame> /*Frame*/,
	const CefString& /*SchemeName*/,
	CefRefPtr<CefRequest> /*Request*/)
{
	return new FAwvLocalFileResourceHandler(ProjectDirNormalized);
}
