#include "../../tools/cef_host/LocalAssets.h"
#include "BrowserPageMessages.h"
#include "../../tools/cef_host/AssetStream.h"
#include "../../tools/browser_shared/BrowserLocalUri.h"
#include "check.h"
#include <chrono>
#include <fstream>
#include <stdexcept>

using namespace osfui::cefhost;
using osfui::browser::PageMessageGate;
using osfui::browser::PendingMessages;

int main()
{
    using Push = PendingMessages::PushResult;
    PendingMessages pending;
    for (int i = 0; i < 64; ++i) CHECK(pending.Push(std::to_string(i)) == Push::Retained);
    CHECK(pending.Push("newest") == Push::FirstDrop);
    CHECK(pending.Push("newer") == Push::Dropped); // warn once per drain
    auto messages = pending.Take();
    CHECK(messages.size() == 64 && messages.front() == "2" && messages.back() == "newer");
    CHECK(pending.Take().empty());
    CHECK(pending.Push(std::string(PendingMessages::maxBytes, 'x')) == Push::Retained);
    CHECK(pending.Push("replacement") == Push::FirstDrop);
    CHECK(pending.Push(std::string(PendingMessages::maxBytes + 1, 'x')) == Push::Dropped);
    messages = pending.Take();
    CHECK(messages.size() == 1 && messages.front() == "replacement");
    CHECK(pending.Push(std::string(PendingMessages::maxBytes + 1, 'x')) == Push::FirstDrop);
    CHECK(pending.Push("after drain") == Push::Retained);
    CHECK(pending.Take().size() == 1);

    PageMessageGate gate;
    CHECK(gate.AdmitSize(osfui::browser::kMaxPageMessageBytes).accepted);
    auto rejected = gate.AdmitSize(osfui::browser::kMaxPageMessageBytes + 1);
    CHECK(!rejected.accepted && !rejected.warning.empty());
    rejected = gate.AdmitSize(osfui::browser::kMaxPageMessageBytes + 1);
    CHECK(!rejected.accepted && rejected.warning.empty());
    for (std::uint32_t i = 0; i < osfui::browser::kMaxPageMessagesPerSecond; ++i) CHECK(gate.AdmitRate(5000 + i).accepted);
    rejected = gate.AdmitRate(5999);
    CHECK(!rejected.accepted && !rejected.warning.empty());
    CHECK(gate.AdmitRate(5999).warning.empty());
    CHECK(gate.AdmitRate(6000).accepted); // a new one-second window
    CHECK(SafeAssetPath(L"/acme/menu/index.html"));
    CHECK(SafeAssetPath(L"/shared/my image.png"));
    for (const auto* invalid : { L"", L"index.html", L"//server/file", L"/../outside.txt",
        L"/acme/./file", L"/acme/../../outside.txt", L"/acme\\..\\outside.txt", L"/C:/file",
        L"/acme/file:stream", L"/acme/dir./file", L"/acme/dir /file", L"/acme/%2e%2e/file", L"/acme/\nfile" })
        CHECK(!SafeAssetPath(invalid));
    CHECK(!SafeAssetPath(std::wstring_view(L"/acme/a\0b", 9)));

    const auto fixture = std::filesystem::temp_directory_path() /
        ("osfui-cef-assets-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!std::filesystem::create_directory(fixture)) throw std::runtime_error("fixture already exists");
    struct Cleanup {
        std::filesystem::path path;
        ~Cleanup() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    } cleanup{ fixture }; // Exclusively created test directory, never a caller-supplied path.
    const auto root = fixture / "views";
    std::filesystem::create_directories(root / "acme" / "menu");
    std::ofstream(root / "acme" / "menu" / "index.html") << "fixture";
    std::ofstream(fixture / "outside.txt") << "outside";
    using osfui::browser::IsAllowedViewResourceUri;
    const auto host = osfui::browser::kViewHost;
    CHECK(IsAllowedViewResourceUri(L"data:text/plain,hello", host));
    CHECK(IsAllowedViewResourceUri(L"blob:https://osfui.example/id", host));
    CHECK(!IsAllowedViewResourceUri(L"blob:https://evil.example/id", host));
    CHECK(!IsAllowedViewResourceUri(L"blob:https://osfui.example.evil/id", host));
    CHECK(!IsAllowedViewResourceUri(L"file:///outside.txt", host));
    CHECK(!IsAllowedViewResourceUri(L"https://evil.example/", host));
    for (const auto range : { "bytes=1-3", "bytes=1-", "bytes=-3", "bytes=1-999" }) {
        AssetStream stream;
        CHECK(stream.Open(root / "acme/menu/index.html", false, range));
        CHECK(stream.response.status == 206);
        char buffer[32]{};
        const auto count = stream.Read(buffer, sizeof(buffer));
        CHECK(count == stream.response.length);
        CHECK(std::string(buffer, count) == std::string("fixture").substr(stream.response.offset, stream.response.length));
        CHECK(stream.Read(buffer, sizeof(buffer)) == 0);
    }
    for (const auto range : { "bytes=7-", "bytes=9-2", "bytes=-0" }) CHECK(SelectAssetRange(range, 7).status == 416);
    for (const auto range : { "", "bytes=no", "bytes=0-1,3-4", "bytes=999999999999999999999999-", "items=0-1" })
        CHECK(SelectAssetRange(range, 7).status == 200);
    CHECK(SelectAssetRange("bytes=0-", 0).status == 416);
    CHECK(SelectAssetRange("bytes=-2", 0).status == 416);
    AssetStream head;
    CHECK(head.Open(root / "acme/menu/index.html", true, "bytes=1-2"));
    char headBody[16]{};
    CHECK(head.response.status == 200 && head.response.length == 7 && head.Read(headBody, sizeof(headBody)) == 0);
    CHECK(ResolveAsset(root, L"/acme/menu/index.html") == std::filesystem::canonical(root / "acme/menu/index.html"));
    CHECK(!ResolveAsset(root, L"/acme/menu"));
    CHECK(!ResolveAsset(root, L"/acme/menu/missing.html"));
    CHECK(!ResolveAsset(root, L"/../outside.txt"));
    CHECK(!ResolveAsset(fixture / "missing", L"/index.html"));
    std::error_code ec;
    std::filesystem::create_directory_symlink(fixture, root / "escape", ec);
    if (!ec) CHECK(!ResolveAsset(root, L"/escape/outside.txt"));
    else std::printf("SKIP symlink escape: platform denied symlink creation (%s)\n", ec.message().c_str());
    std::printf("cef_assets_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
