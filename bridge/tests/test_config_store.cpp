#include "doctest/doctest.h"
#include "rackbridge/bridge/config_store.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
using namespace rackbridge;
using namespace rackbridge::bridge;

static std::filesystem::path fresh(const char* name) {
  const auto dir = std::filesystem::temp_directory_path() / name;
  std::filesystem::remove_all(dir);
  return dir;
}

static std::string slurp(const std::filesystem::path& p) {
  std::ifstream in(p);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

TEST_CASE("config store writes defaults when the file is missing and reads them back") {
  const auto dir = fresh("rackbridge-test-config");
  ConfigStore store(dir);
  const StudioConfig c = store.load();           // creates dir + config.json with defaults
  CHECK(std::filesystem::exists(dir / "config.json"));
  CHECK(c.deviceName == "Clarett");
  StudioConfig c2 = c; c2.trimMs = 2.5;
  REQUIRE(store.save(c2));
  CHECK(store.load().trimMs == 2.5);
  CHECK_FALSE(std::filesystem::exists(dir / "config.json.tmp"));   // the temporary was renamed into place
  std::filesystem::remove_all(dir);
}

TEST_CASE("a corrupt file is kept aside and defaults are used") {
  const auto dir = fresh("rackbridge-test-config2");
  std::filesystem::create_directories(dir);
  { FILE* f = fopen((dir / "config.json").c_str(), "w"); fputs("{broken", f); fclose(f); }
  ConfigStore store(dir);
  CHECK(store.load().deviceName == "Clarett");
  CHECK(std::filesystem::exists(dir / "config.json.broken"));
  CHECK(slurp(dir / "config.json.broken") == "{broken");          // the user's text is kept verbatim
  CHECK(std::filesystem::exists(dir / "config.json"));             // and the defaults are written in its place
  std::filesystem::remove_all(dir);
}

TEST_CASE("fields of a readable file survive a load, and save fails cleanly when the directory cannot be written") {
  const auto dir = fresh("rackbridge-test-config3");
  ConfigStore store(dir);
  StudioConfig c;
  c.deviceName = "Built-in";
  c.es5Enabled = false;
  c.es8OutDeviceChannels = {{1, 2, 3, 4, 5, 6, 7, 8}};
  REQUIRE(store.save(c));
  const StudioConfig back = store.load();
  CHECK(back.deviceName == "Built-in");
  CHECK_FALSE(back.es5Enabled);
  CHECK(back.es8OutDeviceChannels[7] == 8);
  // A path under a regular file can never be a directory.
  { FILE* f = fopen((dir / "plain").c_str(), "w"); fclose(f); }
  ConfigStore bad(dir / "plain" / "sub");
  CHECK_FALSE(bad.save(c));
  CHECK(bad.load().deviceName == "Clarett");                       // never throws; defaults
  std::filesystem::remove_all(dir);
}

TEST_CASE("the hardware lock is exclusive even between two opens in one process, and unlock is idempotent") {
  const auto dir = fresh("rackbridge-test-lock");
  std::filesystem::create_directories(dir);
  HardwareLock a(dir), b(dir);
  CHECK(a.tryLock());
  CHECK_FALSE(a.tryLock());   // already held by this very object
  CHECK_FALSE(b.tryLock());
  a.unlock();
  a.unlock();
  CHECK(b.tryLock());
  b.unlock();
  std::filesystem::remove_all(dir);
}

TEST_CASE("the lock is released when its holder is destroyed") {
  const auto dir = fresh("rackbridge-test-lock2");
  std::filesystem::create_directories(dir);
  HardwareLock b(dir);
  {
    HardwareLock a(dir);
    REQUIRE(a.tryLock());
    CHECK_FALSE(b.tryLock());
  }
  CHECK(b.tryLock());
  b.unlock();
  std::filesystem::remove_all(dir);
}

TEST_CASE("the default directory is Application Support/RackBridge unless RACKBRIDGE_CONFIG_DIR overrides it") {
  const char* prev = std::getenv("RACKBRIDGE_CONFIG_DIR");
  const std::string saved = prev ? prev : "";
  unsetenv("RACKBRIDGE_CONFIG_DIR");
  const auto def = ConfigStore::defaultDir();
  CHECK(def.filename() == "RackBridge");
  CHECK(def.parent_path().filename() == "Application Support");
  setenv("RACKBRIDGE_CONFIG_DIR", "/tmp/rackbridge-override", 1);
  CHECK(ConfigStore::defaultDir() == std::filesystem::path("/tmp/rackbridge-override"));
  if (prev) setenv("RACKBRIDGE_CONFIG_DIR", saved.c_str(), 1); else unsetenv("RACKBRIDGE_CONFIG_DIR");
}
