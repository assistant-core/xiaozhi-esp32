"""Run Ota::Upgrade on the host: what it writes and which images it refuses."""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]


def function(source, signature):
    start = source.index(signature)
    brace = source.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


STUBS = r'''
#include <algorithm>
#include <charconv>
#include <system_error>
#include <vector>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); _Exit(1); } } while (0)
template <typename... T> void Log(T&&...) {}
#define TAG ""
#define ESP_LOGI(...) Log(__VA_ARGS__)
#define ESP_LOGW(...) Log(__VA_ARGS__)
#define ESP_LOGE(...) Log(__VA_ARGS__)
using esp_err_t = int;
constexpr int ESP_OK = 0, ESP_ERR_OTA_VALIDATE_FAILED = 1, MALLOC_CAP_INTERNAL = 0;
constexpr int OTA_WITH_SEQUENTIAL_WRITES = 0;
constexpr uint32_t ESP_APP_DESC_MAGIC_WORD = 0xABCD5432;
struct esp_image_header_t { uint8_t bytes[24]; };
struct esp_image_segment_header_t { uint32_t load_addr, data_len; };
struct esp_app_desc_t {
    uint32_t magic_word, secure_version, reserv1[2];
    char version[32], project_name[32], time[16], date[16], idf_ver[32];
    uint8_t app_elf_sha256[32];
    uint32_t reserv2[20];
};
static_assert(sizeof(esp_app_desc_t) == 256);
struct esp_partition_t { const char* label; unsigned long address; } partition{"ota_1", 0};
using esp_ota_handle_t = int;
std::string flash;
int begun = 0, booted = 0, buffers = 0;
const esp_partition_t* esp_ota_get_next_update_partition(void*) { return &partition; }
int esp_ota_begin(const esp_partition_t*, int, int* handle) { begun++; *handle = 1; return ESP_OK; }
int esp_ota_write(int handle, const void* data, size_t size) {
    if (handle != 1) return 2;
    flash.append(static_cast<const char*>(data), size);
    return ESP_OK;
}
int esp_ota_abort(int) { return ESP_OK; }
int esp_ota_end(int) { return ESP_OK; }
int esp_ota_set_boot_partition(const esp_partition_t*) { booted++; return ESP_OK; }
const char* esp_err_to_name(int) { return ""; }
int64_t esp_timer_get_time() { return 0; }
void* heap_caps_malloc(size_t size, int) { buffers++; return malloc(size); }
void heap_caps_free(void* p) { buffers--; free(p); }
struct NetworkError { std::string ToString() const { return ""; } };
template <typename T = void> using NetworkResult = std::expected<T, NetworkError>;
std::string image;
size_t chunk = 4096, sent = 0;
struct Http {
    NetworkResult<> Open(const char*, const std::string&) { sent = 0; return {}; }
    NetworkResult<int> GetStatusCode() { return 200; }
    size_t GetBodyLength() { return image.size(); }
    NetworkResult<int> Read(char* out, size_t size) {
        size = std::min({size, chunk, image.size() - sent});
        memcpy(out, image.data() + sent, size);
        sent += size;
        return static_cast<int>(size);
    }
    void Close() {}
};
struct Network { std::unique_ptr<Http> CreateHttp(int) { return std::make_unique<Http>(); } };
struct Board {
    Network network;
    static Board& GetInstance() { static Board board; return board; }
    Network* GetNetwork() { return &network; }
};
struct Ota {
    static bool Upgrade(const std::string& firmware_url,
                        std::function<void(int progress, size_t speed)> callback,
                        const std::string& expected_version = "");
    static std::expected<std::vector<int>, std::string> ParseVersion(const std::string& version);
    static bool IsNewVersionAvailable(const std::string& currentVersion,
                                      const std::string& newVersion);
};
'''

MAIN = r'''
std::string Image(const char* version, uint32_t magic = ESP_APP_DESC_MAGIC_WORD) {
    std::string data(100000, '\0');
    for (size_t i = 0; i < data.size(); i++) data[i] = static_cast<char>(i * 7 + i / 251);
    esp_app_desc_t desc{};
    desc.magic_word = magic;
    snprintf(desc.version, sizeof(desc.version), "%s", version);
    memcpy(data.data() + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t), &desc,
           sizeof(desc));
    return data;
}
bool Upgrade(const std::string& expected) {
    flash.clear();
    begun = booted = 0;
    bool done = Ota::Upgrade("http://a/fw.bin", nullptr, expected);
    CHECK(buffers == 0);
    return done;
}
int main() {
    // Whatever the network splits it into, the image arrives whole.
    for (size_t size : {4096, 1460, 100, 1}) {
        chunk = size;
        image = Image("2.6.3");
        CHECK(Upgrade("2.6.3") && begun == 1 && booted == 1 && flash == image);
    }
    chunk = 100;  // the description comes in pieces
    // An older build than the server announced: it would be offered again at
    // every boot. Refused before the partition is erased.
    image = Image("2.6.2");
    CHECK(!Upgrade("2.6.3") && begun == 0 && booted == 0 && flash.empty());
    CHECK(sent < 4096);  // and before it is downloaded
    CHECK(Upgrade("") && booted == 1);  // installed by hand: any version
    // Not an application: an error page or a merged flash image.
    image = Image("2.6.3", 0x12345678);
    CHECK(!Upgrade("2.6.3") && begun == 0);
    CHECK(!Upgrade("") && begun == 0);
    image = "<html>not found</html>";
    CHECK(!Upgrade("2.6.3") && booted == 0);
    // Installed once, these are not offered again.
    image = Image("2.7.0");
    for (auto expected : {"2.7", "02.7.0", "2.6.9"}) CHECK(Upgrade(expected) && booted == 1);
    // Our builds add a fourth number to upstream's version.
    image = Image("2.6.0.2");
    for (auto expected : {"2.6.0", "2.6.0.1", "2.6.0.2"}) CHECK(Upgrade(expected) && booted == 1);
    for (auto expected : {"2.6.0.3", "2.6.0.10", "2.6.1", "2.6.1.1"}) CHECK(!Upgrade(expected) && begun == 0);
    // These are, or could never be updated.
    image = Image("2.7");
    CHECK(!Upgrade("2.7.0") && begun == 0);
    image = Image("2.7.0-dirty");
    CHECK(!Upgrade("2.7.0") && begun == 0);
    // A version that fills the field has no end mark.
    image = Image("2.6.3");
    memset(image.data() + 32 + 16, '9', 32);
    CHECK(Upgrade(std::string(32, '9')) && !Upgrade("2.6.3"));
}
'''


@unittest.skipUnless(shutil.which("c++"), "requires a host C++ compiler")
class OtaUpgradeTest(unittest.TestCase):
    def test_upgrade(self):
        source = (ROOT / "main/ota.cc").read_text()
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "test.cc"
            path.write_text("\n".join([
                STUBS, *(function(source, signature) for signature in (
                    "std::expected<std::vector<int>, std::string> Ota::ParseVersion(",
                    "bool Ota::IsNewVersionAvailable(", "bool Ota::Upgrade(")), MAIN]))
            binary = str(path.with_suffix(""))
            build = subprocess.run(["c++", "-std=c++23", "-fsanitize=address,undefined", str(path),
                                    "-o", binary], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([binary], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_the_announced_version_is_checked(self):
        # Both ways in from the server's answer pass the version on.
        application = (ROOT / "main/application.cc").read_text()
        self.assertRegex(function(application, "bool Application::UpgradeFirmware("),
                         r"\},\s*version\);")
        self.assertIn("UpgradeFirmware(ota_->GetFirmwareUrl(), ota_->GetFirmwareVersion())",
                      application)


if __name__ == "__main__":
    unittest.main()
