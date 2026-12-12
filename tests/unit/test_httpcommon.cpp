/**
 * @file tests/unit/test_httpcommon.cpp
 * @brief Test src/httpcommon.*.
 */
// test imports
#include "../tests_common.h"

// lib imports
#include <curl/curl.h>
#include <filesystem>
#include <fstream>

// local imports
#include <src/httpcommon.h>
#include <src/config.h>
#include <src/protocol_test.h>

extern const std::string PUBLIC_CERT;
namespace nvhttp {
  void load_state();
}

namespace {
  struct PairingState : testing::Test {
    const std::string path = (std::filesystem::temp_directory_path() /
      ("apollo-state-" + uuid_util::uuid_t::generate().string() + ".json")).string();
    const std::string previous_path = config::nvhttp.file_state;
    const std::string previous_id = http::unique_id;
    const uuid_util::uuid_t previous_uuid = http::uuid;

    void SetUp() override {
      config::nvhttp.file_state = path;
    }

    void TearDown() override {
      nvhttp::test::reset();
      config::nvhttp.file_state = previous_path;
      http::unique_id = previous_id;
      http::uuid = previous_uuid;
      std::filesystem::remove(path);
    }
  };
}

TEST_F(PairingState, CredentialChangesPreserveTypedState) {
  using json = nlohmann::json;
  const json device = {{"name", "Test"}, {"cert", PUBLIC_CERT}, {"perm", 256},
    {"allow_client_commands", false}, {"always_use_virtual_display", true}, {"enable_legacy_ordering", false},
    {"do", json::array({{{"cmd", "test"}, {"elevated", false}}})}, {"undo", json::array()}};
  const json root = {{"uniqueid", uuid_util::uuid_t::generate().string()}, {"named_devices", json::array({device})}};
  std::ofstream(path) << json {{"root", root}, {"extra", nullptr}};
  ASSERT_EQ(http::save_user_creds(path, "first", "fixture"), 0);
  ASSERT_EQ(http::save_user_creds(path, "second", "changed"), 0);
  const auto saved = json::parse(std::ifstream(path));
  EXPECT_EQ(saved.at("root"), root);
  EXPECT_TRUE(saved.at("extra").is_null());
  EXPECT_EQ(saved.at("username"), "second");
  ASSERT_NO_THROW(nvhttp::load_state());
  const auto clients = nvhttp::get_all_clients();
  ASSERT_EQ(clients.size(), 1u);
  EXPECT_EQ(clients.at(0).at("perm"), 256);
  EXPECT_EQ(clients.at(0).at("allow_client_commands"), false);
}

TEST_F(PairingState, RecoversStringifiedDevicesWithoutExpandingPermissions) {
  using json = nlohmann::json;
  json device = {{"cert", PUBLIC_CERT}, {"enable_legacy_ordering", "false"},
    {"allow_client_commands", "false"}, {"always_use_virtual_display", "true"},
    {"do", json::array({{{"cmd", "test"}, {"elevated", "false"}}})}};
  json root = {{"uniqueid", uuid_util::uuid_t::generate().string()}, {"named_devices", ""}};
  std::ofstream(path) << json {{"root", root}};
  ASSERT_NO_THROW(nvhttp::load_state());
  EXPECT_TRUE(nvhttp::get_all_clients().empty());
  for (const auto &mask : json::array({"256", "0", "256x", "-1", "4294967296", -1, 1.5, true, nullptr})) {
    device["perm"] = mask;
    root["named_devices"] = json::array({device});
    std::ofstream(path) << json {{"root", root}};
    ASSERT_NO_THROW(nvhttp::load_state());
    const auto clients = nvhttp::get_all_clients();
    ASSERT_EQ(clients.size(), 1u);
    const auto &client = clients.at(0);
    EXPECT_EQ(client.at("perm"), mask == "256" ? 256 : 0);
    EXPECT_EQ(client.at("enable_legacy_ordering"), false);
    EXPECT_EQ(client.at("allow_client_commands"), false);
    EXPECT_EQ(client.at("always_use_virtual_display"), true);
    EXPECT_EQ(client.at("do").at(0).at("elevated"), false);
  }
}

TEST_F(PairingState, RefusesToOverwriteInvalidState) {
  for (const std::string contents : {"{", "[]", "null", "{} trailing"}) {
    std::ofstream(path) << contents;
    EXPECT_NE(http::save_user_creds(path, "test", "fixture"), 0);
    std::ifstream input(path);
    std::string unchanged;
    std::getline(input, unchanged);
    EXPECT_EQ(unchanged, contents);
  }
}

struct UrlEscapeTest: testing::TestWithParam<std::tuple<std::string, std::string>> {};

TEST_P(UrlEscapeTest, Run) {
  const auto &[input, expected] = GetParam();
  ASSERT_EQ(http::url_escape(input), expected);
}

INSTANTIATE_TEST_SUITE_P(
  UrlEscapeTests,
  UrlEscapeTest,
  testing::Values(
    std::make_tuple("igdb_0123456789", "igdb_0123456789"),
    std::make_tuple("../../../", "..%2F..%2F..%2F"),
    std::make_tuple("..*\\", "..%2A%5C")
  )
);

struct UrlGetHostTest: testing::TestWithParam<std::tuple<std::string, std::string>> {};

TEST_P(UrlGetHostTest, Run) {
  const auto &[input, expected] = GetParam();
  ASSERT_EQ(http::url_get_host(input), expected);
}

INSTANTIATE_TEST_SUITE_P(
  UrlGetHostTests,
  UrlGetHostTest,
  testing::Values(
    std::make_tuple("https://images.igdb.com/example.txt", "images.igdb.com"),
    std::make_tuple("http://localhost:8080", "localhost"),
    std::make_tuple("nonsense!!}{::", "")
  )
);

struct DownloadFileTest: testing::TestWithParam<std::tuple<std::string, std::string>> {};

TEST_P(DownloadFileTest, Run) {
  const auto &[url, filename] = GetParam();
  const std::string test_dir = platf::appdata().string() + "/tests/";
  std::string path = test_dir + filename;
  ASSERT_TRUE(http::download_file(url, path, CURL_SSLVERSION_TLSv1_0));
}

#ifdef SUNSHINE_BUILD_FLATPAK
// requires running `npm run serve` prior to running the tests
constexpr const char *URL_1 = "http://0.0.0.0:3000/hello.txt";
constexpr const char *URL_2 = "http://0.0.0.0:3000/hello-redirect.txt";
#else
constexpr const char *URL_1 = "https://httpbin.org/base64/aGVsbG8h";
constexpr const char *URL_2 = "https://httpbin.org/redirect-to?url=/base64/aGVsbG8h";
#endif

INSTANTIATE_TEST_SUITE_P(
  DownloadFileTests,
  DownloadFileTest,
  testing::Values(
    std::make_tuple(URL_1, "hello.txt"),
    std::make_tuple(URL_2, "hello-redirect.txt")
  )
);
