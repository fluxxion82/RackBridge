#include "doctest/doctest.h"
#include "rackbridge/bridge/config_store.h"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <thread>
#include <sys/stat.h>   // chmod
#include <unistd.h>   // mkdtemp
#include <vector>
using namespace rackbridge;
using namespace rackbridge::bridge;

// A new, empty directory unique to this call (mkdtemp), so concurrent runs (Debug and TSan builds, ctest -j) never
// share or delete each other's files. Tests that want a directory that does not exist yet use a child of it.
static std::filesystem::path fresh(const char* name) {
  std::string tmpl = (std::filesystem::temp_directory_path() / (std::string(name) + ".XXXXXX")).string();
  REQUIRE(mkdtemp(tmpl.data()) != nullptr);
  return std::filesystem::path(tmpl);
}

static std::string slurp(const std::filesystem::path& p) {
  std::ifstream in(p);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

static void spit(const std::filesystem::path& p, const char* text) {
  FILE* f = fopen(p.c_str(), "w");
  REQUIRE(f != nullptr);
  fputs(text, f);
  fclose(f);
}

// Names in dir other than config.json (and its .broken): what a save may have left behind.
static std::vector<std::string> leftovers(const std::filesystem::path& dir) {
  std::vector<std::string> out;
  for (const auto& e : std::filesystem::directory_iterator(dir)) {
    const std::string n = e.path().filename().string();
    if (n != "config.json" && n != "config.json.broken") out.push_back(n);
  }
  return out;
}

TEST_CASE("config store writes the first-run setup when the file is missing and reads it back (Phase G: empty)") {
  const auto root = fresh("rackbridge-test-config");
  const auto dir = root / "RackBridge";          // does not exist yet
  ConfigStore store(dir);
  const StudioConfig c = store.load();           // creates dir + config.json with the first-run setup
  CHECK(std::filesystem::exists(dir / "config.json"));
  CHECK(c.origin == StudioOrigin::Explicit);     // Phase G: no interface, no module, nothing named
  CHECK(c.studio.devices.empty());
  CHECK(c.studio.modules.empty());
  CHECK(c.deviceName == "");
  CHECK(slurp(dir / "config.json").find("Clarett") == std::string::npos);
  CHECK(store.load().studio.devices.empty());    // read back as written: still empty, still explicit
  CHECK(store.load().studioRefused == "");
  StudioConfig c2 = c; c2.trimMs = 2.5;
  REQUIRE(store.save(c2));
  CHECK(store.load().trimMs == 2.5);
  CHECK(leftovers(dir).empty());                                   // the temporary was renamed into place
  std::filesystem::remove_all(root);
}

TEST_CASE("a corrupt file is kept aside and defaults are used") {
  const auto dir = fresh("rackbridge-test-config2");
  std::filesystem::create_directories(dir);
  { FILE* f = fopen((dir / "config.json").c_str(), "w"); fputs("{broken", f); fclose(f); }
  ConfigStore store(dir);
  CHECK(store.load().studio.devices.empty());                      // Phase G: the first-run setup, empty
  CHECK(std::filesystem::exists(dir / "config.json.broken"));
  CHECK(slurp(dir / "config.json.broken") == "{broken");          // the user's text is kept verbatim
  CHECK(std::filesystem::exists(dir / "config.json"));             // and the first-run setup is written in its place
  std::filesystem::remove_all(dir);
}

TEST_CASE("a corrupt file replaces an older config.json.broken") {
  const auto dir = fresh("rackbridge-test-config-broken2");
  std::filesystem::create_directories(dir);
  spit(dir / "config.json.broken", "older broken text");
  spit(dir / "config.json", "[1, 2");
  ConfigStore store(dir);
  CHECK(store.load().studio.devices.empty());
  CHECK(slurp(dir / "config.json.broken") == "[1, 2");             // the newer text wins
  CHECK(store.load().studio.devices.empty());                     // and the first-run setup written in its place parses
  CHECK(slurp(dir / "config.json.broken") == "[1, 2");             // a good file leaves .broken alone
  CHECK(leftovers(dir).empty());
  std::filesystem::remove_all(dir);
}

TEST_CASE("concurrent saves through two stores never interleave: every result is one whole config") {
  const auto dir = fresh("rackbridge-test-config-race");
  ConfigStore a(dir), b(dir);
  REQUIRE(a.save(StudioConfig{}));
  auto writer = [](ConfigStore& st, const char* name, double trim) {
    StudioConfig c;
    c.deviceName = name;
    c.trimMs = trim;
    for (int i = 0; i < 100; ++i) CHECK(st.save(c));
  };
  std::thread ta([&] { writer(a, "Device A with a fairly long name to make the file bigger", 1.0); });
  std::thread tb([&] { writer(b, "B", -1.0); });
  ta.join();
  tb.join();
  const StudioConfig back = ConfigStore(dir).load();
  CHECK_FALSE(std::filesystem::exists(dir / "config.json.broken"));
  const bool isA = back.deviceName.rfind("Device A", 0) == 0 && back.trimMs == 1.0;
  const bool isB = back.deviceName == "B" && back.trimMs == -1.0;
  CHECK((isA || isB));
  CHECK(leftovers(dir).empty());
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
  CHECK(bad.load().studio.devices.empty());                       // never throws; the first-run setup (Phase G)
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

TEST_CASE("the hardware lock ignores RACKBRIDGE_CONFIG_DIR; only the test-only RACKBRIDGE_LOCK_DIR moves it") {
  const char* prevConfig = std::getenv("RACKBRIDGE_CONFIG_DIR");
  const char* prevLock = std::getenv("RACKBRIDGE_LOCK_DIR");
  const std::string savedConfig = prevConfig ? prevConfig : "", savedLock = prevLock ? prevLock : "";
  setenv("RACKBRIDGE_CONFIG_DIR", "/tmp/rackbridge-custom-config", 1);
  unsetenv("RACKBRIDGE_LOCK_DIR");
  CHECK(HardwareLock::defaultDir() == ConfigStore::userDir());
  CHECK(HardwareLock::defaultDir().filename() == "RackBridge");
  CHECK(HardwareLock::defaultDir().parent_path().filename() == "Application Support");
  CHECK(ConfigStore::defaultDir() != HardwareLock::defaultDir());
  setenv("RACKBRIDGE_LOCK_DIR", "/tmp/rackbridge-test-lock-dir", 1);
  CHECK(HardwareLock::defaultDir() == std::filesystem::path("/tmp/rackbridge-test-lock-dir"));
  if (prevConfig) setenv("RACKBRIDGE_CONFIG_DIR", savedConfig.c_str(), 1); else unsetenv("RACKBRIDGE_CONFIG_DIR");
  if (prevLock) setenv("RACKBRIDGE_LOCK_DIR", savedLock.c_str(), 1); else unsetenv("RACKBRIDGE_LOCK_DIR");
}

TEST_CASE("a version-1 file loads as version 2 with identity trims and stays untouched; the next save writes version 4 (M7, phase H)") {
  const auto dir = fresh("rb-config-v1");
  const char* v1 = R"({"version":1,"deviceName":"Clarett","es5Enabled":true,"trimMs":0.5})";
  spit(dir / "config.json", v1);
  ConfigStore store(dir);
  const StudioConfig cfg = store.load();
  CHECK(cfg.version == 2);
  CHECK(cfg.es8OutScale[3] == 1.0f);
  CHECK(cfg.trimMs == 0.5);
  CHECK(slurp(dir / "config.json") == v1);   // no read-modify-write: another process's newer save would be lost
  CHECK(leftovers(dir).empty());
  REQUIRE(store.save(cfg));
  const std::string text = slurp(dir / "config.json");
  CHECK(text.find("\"version\":4") != std::string::npos);   // M7: the migrated studio, none of v2's device keys; phase H: v4
  CHECK(text.find("\"modules\"") != std::string::npos);
  CHECK(slurp(dir / "config.v2.json") == v1);                  // the file as it was, kept once before the first v3 save
  CHECK(text.find("\"es8OutScale\"") == std::string::npos);
  CHECK(text.find("\"name\":\"Clarett\"") != std::string::npos);
  std::filesystem::remove_all(dir);
}

// Phase H: the owner's topology A as saved before version 4 (scripts/hil/fixtures/config-topology-a.json): it loads with
// its wiring recorded (the ES-3 on the ES-8's ADAT out, nothing to confirm), the file is left as it is until a save, and
// the save writes version 4 with the ES-3's "adatPort".
TEST_CASE("a version-3 file loads with its wiring recorded and stays untouched; the next save writes version 4 (phase H)") {
  const auto dir = fresh("rb_cfg_v3_wiring");
  const char* v3 = R"({"version":3,"trimMs":0.0,"inputTrims":[],"inputsAllowed":true,"devices":[{"id":"dev1","uid":"","name":"ES-8"}],)"
                   R"("liveDevice":{"uid":"","name":"Clarett 8Pre","channel":1},"modules":[)"
                   R"({"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]},)"
                   R"({"id":"es3","type":"es3","label":"ES-3","device":"dev1","outs":[9,10,11,12,13,14,15,16]},)"
                   R"({"id":"es5","type":"es5","label":"ES-5","host":"es8","pair":4}],"outputTrims":{},"deviceTrimMs":{"dev1":0.0}})";
  spit(dir / "config.json", v3);
  ConfigStore store(dir);
  const StudioConfig cfg = store.load();
  CHECK(cfg.studioRefused == "");
  const StudioModule* es3 = findModule(cfg.studio, "es3");
  REQUIRE(es3 != nullptr);
  CHECK(es3->adatPort == "es8");
  CHECK_FALSE(es3->wiringToConfirm);
  CHECK(slurp(dir / "config.json") == v3);
  REQUIRE(store.save(cfg));
  const std::string text = slurp(dir / "config.json");
  CHECK(text.find("\"version\":4") != std::string::npos);
  CHECK(text.find("\"adatPort\":\"es8\"") != std::string::npos);
  CHECK(text.find("wiringToConfirm") == std::string::npos);
  std::filesystem::remove_all(dir);
}

TEST_CASE("load leaves a version-2 file untouched") {
  const auto dir = fresh("rb-config-v2");
  ConfigStore store(dir);
  spit(dir / "config.json", R"({"version":2,"deviceName":"Clarett","es5Enabled":true})");   // M7: a save writes v3
  const std::string before = slurp(dir / "config.json");
  REQUIRE(before.find("\"version\":2") != std::string::npos);
  const StudioConfig cfg = store.load();
  CHECK(cfg.version == 2);
  CHECK(slurp(dir / "config.json") == before);
  std::filesystem::remove_all(dir);
}

TEST_CASE("load of a version-1 file in a read-only directory returns the normalised version 2 config") {
  const auto dir = fresh("rb-config-v1-ro");
  const char* v1 = R"({"version":1,"deviceName":"Clarett","es5Enabled":true,"trimMs":0.5})";
  spit(dir / "config.json", v1);
  ConfigStore store(dir);
  REQUIRE(chmod(dir.c_str(), 0555) == 0);
  const StudioConfig cfg = store.load();
  chmod(dir.c_str(), 0755);
  CHECK(cfg.version == 2);
  CHECK(cfg.trimMs == 0.5);
  for (float s : cfg.es8OutScale) CHECK(s == 1.0f);
  CHECK(slurp(dir / "config.json") == v1);   // the file stays as it was
  std::filesystem::remove_all(dir);
}

// ---- M7: backups and recovery (design §5.2, §5.3) ------------------------------------------------------------------

namespace {
// An explicit studio: the migrated default with an ES-3 added, read back from its v3 text.
StudioConfig explicitStudio() {
  StudioConfig c;
  StudioModule es3;
  es3.id = "es3";
  es3.type = ModuleType::Es3;
  es3.label = "ES-3";
  es3.device = "dev1";
  es3.outs = {1, 2, 3, 4, 5, 6, 7, 8};
  c.studio.modules.push_back(es3);
  c.origin = StudioOrigin::Explicit;
  REQUIRE(studioError(c.studio) == "");
  return c;
}
}  // namespace

TEST_CASE("Phase G review: a config.json that cannot be read is never saved over; an applied setup keeps it aside first") {
  const auto dir = fresh("rackbridge-test-config-unreadable");
  const char* good = R"({"version":3,"devices":[{"id":"dev1","uid":"ES8-UID","name":"ES-8"}],"liveDevice":{"name":"ES-8"},
    "modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]}]})";
  spit(dir / "config.json", good);
  REQUIRE(::chmod((dir / "config.json").c_str(), 0000) == 0);
  if (FILE* f = std::fopen((dir / "config.json").c_str(), "rb")) {   // root reads anything: nothing to test
    std::fclose(f);
    MESSAGE("skipped: the file stays readable at mode 000 (running as root)");
    ::chmod((dir / "config.json").c_str(), 0644);
    std::filesystem::remove_all(dir);
    return;
  }
  ConfigStore store(dir);
  const StudioConfig c = store.load();
  CHECK(c.studioRefused == (dir / "config.json").string() + " cannot be read (Permission denied)");
  CHECK(c.studio.devices.empty());                              // the session runs on the empty setup
  CHECK(store.saveOutcome(c) == ConfigStore::SaveOutcome::Withheld);
  StudioConfig trim = c;
  trim.trimMs = 2.0;                                            // a timing trim, the inputs switch: this session only
  trim.inputsAllowed = false;
  CHECK(store.saveOutcome(trim) == ConfigStore::SaveOutcome::Withheld);
  CHECK(studioEditRefusal(trim) == c.studioRefused);            // no edit clears it (setConfig recomputes with this)
  REQUIRE(::chmod((dir / "config.json").c_str(), 0644) == 0);
  CHECK(slurp(dir / "config.json") == good);                    // byte for byte as it was
  REQUIRE(::chmod((dir / "config.json").c_str(), 0000) == 0);
  StudioConfig applied = explicitStudio();                      // a setup applied in Edit setup: the refusal cleared
  applied.trimMs = 2.0;
  REQUIRE(store.save(applied));
  REQUIRE(::chmod((dir / "config.json.unreadable").c_str(), 0644) == 0);
  CHECK(slurp(dir / "config.json.unreadable") == good);         // kept aside, byte for byte
  CHECK(store.load().studio.modules.size() == applied.studio.modules.size());   // the applied setup, read back
  CHECK(store.load().studioRefused == "");
  std::filesystem::remove_all(dir);
}

TEST_CASE("Phase G review: a failed save over an unreadable config.json leaves the original at its path, byte for byte") {
  const auto dir = fresh("rackbridge-test-config-unreadable-fail");
  const char* good = R"({"version":3,"devices":[],"liveDevice":{"uid":"","name":"","channel":1},"modules":[]})";
  spit(dir / "config.json", good);
  REQUIRE(::chmod((dir / "config.json").c_str(), 0000) == 0);
  ConfigStore store(dir);
  const StudioConfig c = store.load();
  REQUIRE(c.studioRefused != "");
  REQUIRE(::chmod(dir.c_str(), 0555) == 0);   // no temp file can be created: the replacement cannot be written
  StudioConfig applied = firstRunConfig();
  applied.trimMs = 2.0;
  const bool saved = store.save(applied);
  ::chmod(dir.c_str(), 0755);
  if (saved) {   // root writes anywhere: nothing to test
    MESSAGE("skipped: the directory stayed writable (running as root)");
    std::filesystem::remove_all(dir);
    return;
  }
  CHECK(std::filesystem::exists(dir / "config.json"));            // never moved aside before the replacement exists
  CHECK_FALSE(std::filesystem::exists(dir / "config.json.unreadable"));
  REQUIRE(::chmod((dir / "config.json").c_str(), 0644) == 0);
  CHECK(slurp(dir / "config.json") == good);
  std::filesystem::remove_all(dir);
}

// ---- Phase G review round 2: the unreadable original is never moved, its recovery copies never replaced -------------

namespace {
const char* kUnreadableOriginal = R"({"version":3,"devices":[{"id":"dev1","uid":"ES8-UID","name":"ES-8"}],"liveDevice":{"name":"ES-8"},
  "modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","link":"usb","outs":[1,2,3,4,5,6,7,8],"ins":[1,2,3,4]}]})";

// kUnreadableOriginal as dir's config.json at mode 000; false when it stays readable (running as root): skip.
bool writeUnreadableOriginal(const std::filesystem::path& dir) {
  spit(dir / "config.json", kUnreadableOriginal);
  REQUIRE(::chmod((dir / "config.json").c_str(), 0000) == 0);
  if (FILE* f = std::fopen((dir / "config.json").c_str(), "rb")) {
    std::fclose(f);
    MESSAGE("skipped: the file stays readable at mode 000 (running as root)");
    return false;
  }
  return true;
}

// Every name in dir; config.json and its recovery copies made readable (a hard-linked copy shares the original's mode).
std::set<std::string> namesReadable(const std::filesystem::path& dir) {
  std::set<std::string> out;
  for (const auto& e : std::filesystem::directory_iterator(dir)) {
    const std::string n = e.path().filename().string();
    if (n == "config.json" || n.rfind("config.json.unreadable", 0) == 0) ::chmod(e.path().c_str(), 0644);
    out.insert(n);
  }
  return out;
}

// config.json, read through a fresh store, is the original, byte for byte and as a config.
void checkOriginalAtConfigJson(const std::filesystem::path& dir) {
  CHECK(slurp(dir / "config.json") == kUnreadableOriginal);
  const StudioConfig back = ConfigStore(dir).load();
  CHECK(back.studioRefused == "");
  REQUIRE(back.studio.devices.size() == 1);
  CHECK(back.studio.devices[0].uid == "ES8-UID");
  CHECK(back.studio.modules.size() == 1);
}

int failIO(int) { errno = EIO; return -1; }
int failLink(const char*, const char*) { errno = EPERM; return -1; }   // e.g. a file system without hard links
int failRename(const char*, const char*) { errno = EIO; return -1; }
// The directory syncs write() makes, counted; the one numbered gFailDirSyncAt (1-based) fails.
int gDirSyncs = 0, gFailDirSyncAt = 0;
int countedDirSync(const char*) {
  if (++gDirSyncs == gFailDirSyncAt) { errno = EIO; return -1; }
  return 0;
}

StudioConfig appliedSetup(double trim) {
  StudioConfig c = explicitStudio();
  c.trimMs = trim;
  return c;
}
}  // namespace

TEST_CASE("Phase G review round 2: a temporary that cannot be written fails the save; nothing else changes") {
  const auto dir = fresh("rackbridge-test-unreadable-fsync");
  if (!writeUnreadableOriginal(dir)) { std::filesystem::remove_all(dir); return; }
  spit(dir / "config.json.unreadable", "an older copy");
  ConfigStore store(dir);
  REQUIRE(store.load().studioRefused != "");
  ConfigStore::FileOps ops;
  ops.fsync = failIO;
  store.setFileOpsForTesting(ops);
  CHECK(store.saveOutcome(appliedSetup(2.0)) == ConfigStore::SaveOutcome::Failed);
  CHECK(namesReadable(dir) == std::set<std::string>{"config.json", "config.json.unreadable"});   // no temporary, no copy
  CHECK(slurp(dir / "config.json.unreadable") == "an older copy");
  checkOriginalAtConfigJson(dir);
  std::filesystem::remove_all(dir);
}

TEST_CASE("Phase G review round 2: when no hard link can be made the save fails and config.json is never moved") {
  const auto dir = fresh("rackbridge-test-unreadable-link");
  if (!writeUnreadableOriginal(dir)) { std::filesystem::remove_all(dir); return; }
  spit(dir / "config.json.unreadable", "an older copy");
  ConfigStore store(dir);
  REQUIRE(store.load().studioRefused != "");
  ConfigStore::FileOps ops;
  ops.link = failLink;
  store.setFileOpsForTesting(ops);
  CHECK(store.saveOutcome(appliedSetup(2.0)) == ConfigStore::SaveOutcome::Failed);
  CHECK(store.failure() == "could not keep a copy of the unreadable config.json (this disk does not allow a second name "
                           "for a file), so nothing was saved. Make the file readable again and restart Live (or your host), "
                           "or move it somewhere safe yourself and apply again.");
  CHECK(namesReadable(dir) == std::set<std::string>{"config.json", "config.json.unreadable"});
  CHECK(slurp(dir / "config.json.unreadable") == "an older copy");
  checkOriginalAtConfigJson(dir);
  std::filesystem::remove_all(dir);
}

TEST_CASE("Phase G review round 2: a failed install leaves the original at config.json; the retry makes no second copy") {
  const auto dir = fresh("rackbridge-test-unreadable-rename");
  if (!writeUnreadableOriginal(dir)) { std::filesystem::remove_all(dir); return; }
  spit(dir / "config.json.unreadable", "an older copy");
  ConfigStore store(dir);
  REQUIRE(store.load().studioRefused != "");
  ConfigStore::FileOps ops;
  ops.rename = failRename;
  store.setFileOpsForTesting(ops);
  CHECK(store.saveOutcome(appliedSetup(2.0)) == ConfigStore::SaveOutcome::Failed);
  // The copy made before the install stays (copies are never deleted); the older one is not replaced.
  CHECK(namesReadable(dir) == std::set<std::string>{"config.json", "config.json.unreadable", "config.json.unreadable.1"});
  CHECK(slurp(dir / "config.json.unreadable") == "an older copy");
  CHECK(slurp(dir / "config.json.unreadable.1") == kUnreadableOriginal);
  checkOriginalAtConfigJson(dir);
  store.setFileOpsForTesting({});
  REQUIRE(store.save(appliedSetup(2.0)));   // the retry: config.json.unreadable.1 already is this file
  CHECK(namesReadable(dir) == std::set<std::string>{"config.json", "config.json.unreadable", "config.json.unreadable.1"});
  CHECK(slurp(dir / "config.json.unreadable.1") == kUnreadableOriginal);
  CHECK(ConfigStore(dir).load().trimMs == 2.0);
  std::filesystem::remove_all(dir);
}

TEST_CASE("Phase G review round 3: the recovery link is synced before the install; a failed sync fails the save") {
  const auto dir = fresh("rackbridge-test-unreadable-dirsync-link");
  if (!writeUnreadableOriginal(dir)) { std::filesystem::remove_all(dir); return; }
  ConfigStore store(dir);
  REQUIRE(store.load().studioRefused != "");
  ConfigStore::FileOps ops;
  ops.dirSync = countedDirSync;
  store.setFileOpsForTesting(ops);
  gDirSyncs = 0;
  gFailDirSyncAt = 1;   // the sync after the link
  CHECK(store.saveOutcome(appliedSetup(2.0)) == ConfigStore::SaveOutcome::Failed);
  CHECK(gDirSyncs == 1);   // nothing installed after it
  CHECK(store.failure().rfind("could not keep a copy of the unreadable config.json (the copy could not be written to "
                              "disk: ", 0) == 0);
  CHECK(namesReadable(dir) == std::set<std::string>{"config.json", "config.json.unreadable"});   // the copy may stay
  CHECK(slurp(dir / "config.json.unreadable") == kUnreadableOriginal);
  checkOriginalAtConfigJson(dir);
  std::filesystem::remove_all(dir);
}

TEST_CASE("Phase G review round 3: a failed directory sync after the install still counts as saved") {
  const auto dir = fresh("rackbridge-test-unreadable-dirsync-install");
  if (!writeUnreadableOriginal(dir)) { std::filesystem::remove_all(dir); return; }
  ConfigStore store(dir);
  REQUIRE(store.load().studioRefused != "");
  ConfigStore::FileOps ops;
  ops.dirSync = countedDirSync;
  store.setFileOpsForTesting(ops);
  gDirSyncs = 0;
  gFailDirSyncAt = 2;   // the sync after the rename
  CHECK(store.saveOutcome(appliedSetup(2.0)) == ConfigStore::SaveOutcome::Saved);
  CHECK(gDirSyncs == 2);
  CHECK(store.failure() == "");
  CHECK(namesReadable(dir) == std::set<std::string>{"config.json", "config.json.unreadable"});
  CHECK(slurp(dir / "config.json.unreadable") == kUnreadableOriginal);
  CHECK(ConfigStore(dir).load().trimMs == 2.0);   // installed
  gDirSyncs = 0;
  gFailDirSyncAt = 1;   // an ordinary save makes one sync, after its rename
  CHECK(store.saveOutcome(appliedSetup(4.0)) == ConfigStore::SaveOutcome::Saved);
  CHECK(gDirSyncs == 1);
  CHECK(ConfigStore(dir).load().trimMs == 4.0);
  gFailDirSyncAt = 0;
  std::filesystem::remove_all(dir);
}

TEST_CASE("Phase G review round 2: two stores over one unreadable file: the second save keeps no copy of the first's") {
  const auto dir = fresh("rackbridge-test-unreadable-two");
  if (!writeUnreadableOriginal(dir)) { std::filesystem::remove_all(dir); return; }
  ConfigStore a(dir), b(dir);
  REQUIRE(a.load().studioRefused != "");
  REQUIRE(b.load().studioRefused != "");
  REQUIRE(a.save(appliedSetup(1.0)));
  REQUIRE(b.save(appliedSetup(3.0)));   // last writer wins, as for any other save
  CHECK(namesReadable(dir) == std::set<std::string>{"config.json", "config.json.unreadable"});
  CHECK(slurp(dir / "config.json.unreadable") == kUnreadableOriginal);
  const StudioConfig back = ConfigStore(dir).load();
  CHECK(back.trimMs == 3.0);
  CHECK(back.studioRefused == "");
  std::filesystem::remove_all(dir);
}

TEST_CASE("Phase G review round 2: a successful save keeps the original under the first free name and installs the setup") {
  const auto dir = fresh("rackbridge-test-unreadable-ok");
  if (!writeUnreadableOriginal(dir)) { std::filesystem::remove_all(dir); return; }
  spit(dir / "config.json.unreadable", "an older copy");
  ConfigStore store(dir);
  REQUIRE(store.load().studioRefused != "");
  REQUIRE(store.save(appliedSetup(2.0)));
  CHECK(namesReadable(dir) == std::set<std::string>{"config.json", "config.json.unreadable", "config.json.unreadable.1"});
  CHECK(slurp(dir / "config.json.unreadable") == "an older copy");
  CHECK(slurp(dir / "config.json.unreadable.1") == kUnreadableOriginal);
  const StudioConfig back = ConfigStore(dir).load();
  CHECK(back.trimMs == 2.0);
  CHECK(back.studio.modules.size() == appliedSetup(2.0).studio.modules.size());
  CHECK(back.studioRefused == "");
  REQUIRE(store.save(appliedSetup(4.0)));   // an ordinary save afterwards makes no further copy
  CHECK(namesReadable(dir).size() == 3);
  std::filesystem::remove_all(dir);
}

TEST_CASE("M7 config store: the first v3 save keeps the v2 file once") {
  const auto dir = fresh("rackbridge-test-config-v3");
  spit(dir / "config.json", R"({"version":2,"deviceName":"Clarett","trimMs":1.5})");
  ConfigStore store(dir);
  const std::string v2text = slurp(dir / "config.json");
  StudioConfig c = store.load();
  CHECK(c.origin == StudioOrigin::Migrated);
  REQUIRE(store.save(c));                                          // phase B: written as v3, the v2 file kept once
  CHECK(slurp(dir / "config.v2.json") == v2text);
  CHECK(store.load().origin == StudioOrigin::Explicit);           // the migration happened: its modules are explicit now
  StudioConfig x = explicitStudio();
  x.trimMs = 1.5;
  REQUIRE(store.save(x));
  CHECK(slurp(dir / "config.v2.json") == v2text);                 // the v2 file, as it was
  CHECK(store.load().origin == StudioOrigin::Explicit);
  CHECK_FALSE(std::filesystem::exists(dir / "config.v3.json"));   // no other backup (design §5.3)
  x.trimMs = 2.0;
  REQUIRE(store.save(x));
  CHECK(slurp(dir / "config.v2.json") == v2text);                 // made once, never replaced
  // A version-3 file without modules (an older build rewrote it) reads as v2: nothing to recover.
  spit(dir / "config.json", R"({"version":3,"deviceName":"Clarett","es5Enabled":true})");
  CHECK(store.load().origin == StudioOrigin::Migrated);
  std::filesystem::remove_all(dir);
}

TEST_CASE("M7 config store: a refused studio is never saved over; its draft is the v2 backup's studio, else empty") {
  const auto dir = fresh("rackbridge-test-config-refused");
  const char* bad = R"({"version":3,"trimMs":3.5,"devices":[{"id":"dev1","uid":"","name":"ES-8"}],"liveDevice":{"name":"ES-8"},
    "modules":[{"id":"es8","type":"es8","label":"ES-8","device":"dev1","outs":[1,1,3,4,5,6,7,8],"ins":[1,2,3,4]}]})";
  spit(dir / "config.json", bad);
  ConfigStore store(dir);
  StudioConfig c = store.load();
  CHECK(c.studioRefused == "device output 1 is mapped twice (ES-8 out 1 and out 2)");
  c.trimMs = 3.0;
  CHECK_FALSE(store.save(c));
  CHECK(slurp(dir / "config.json") == bad);                       // left as it is
  StudioConfig draft = store.migratedDraft(c);                    // no config.v2.json: Phase G, an empty setup
  CHECK(draft.studioRefused == "");
  CHECK(draft.origin == StudioOrigin::Explicit);
  CHECK(draft.trimMs == 3.0);                                     // the config's own settings stay
  CHECK(draft.studio.modules.empty());
  CHECK(draft.studio.devices.empty());
  CHECK(studioError(draft.studio) == "");
  spit(dir / "config.v2.json", R"({"version":2,"deviceName":"ES-8","es8OutDeviceChannels":[1,2,3,4,5,6,7,8],"es5Enabled":false})");
  draft = store.migratedDraft(c);                                 // from the v2 backup's keys
  CHECK(draft.origin == StudioOrigin::Migrated);
  REQUIRE(draft.studio.modules.size() == 1);
  CHECK(draft.studio.devices[0].name == "ES-8");
  CHECK(draft.studio.modules[0].link == Es8Link::Usb);
  CHECK(draft.studio.modules[0].outs == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8});
  CHECK(studioError(draft.studio) == "");
  CHECK(store.save(draft));
  std::filesystem::remove_all(dir);
}

TEST_CASE("M7 config store review fixes: the backup is published without replacing, and a failed one fails the save (Codex A3, Opus Phase A #5)") {
  const auto dir = fresh("rackbridge-test-config-backup");
  ConfigStore store(dir);
  CHECK(store.writeBackup("first"));
  CHECK(slurp(dir / "config.v2.json") == "first");
  CHECK(store.writeBackup("second"));                    // another save made it first: success, and that one stays
  CHECK(slurp(dir / "config.v2.json") == "first");
  CHECK(leftovers(dir) == std::vector<std::string>{"config.v2.json"});   // no temporary left behind
  std::filesystem::remove(dir / "config.v2.json");
  // A backup that is due and cannot be written: nothing is written, config.json stays the v2 file.
  const char* v2 = R"({"version":2,"deviceName":"Clarett","trimMs":1.5})";
  spit(dir / "config.json", v2);
  StudioConfig c = store.load();
  REQUIRE(::chmod(dir.c_str(), 0555) == 0);
  CHECK_FALSE(store.writeBackup(v2));
  CHECK_FALSE(store.save(c));
  REQUIRE(::chmod(dir.c_str(), 0755) == 0);
  CHECK(slurp(dir / "config.json") == v2);
  CHECK_FALSE(std::filesystem::exists(dir / "config.v2.json"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("M7 config store review fixes: a v3 file that does not parse is refused and left as it is (Opus Phase A #6)") {
  const auto dir = fresh("rackbridge-test-config-v3-broken");
  const char* broken = R"({"version":3,"devices":[{"id":"dev1","uid":"","name":"ES-8"}],, "modules":[]})";
  spit(dir / "config.json", broken);
  ConfigStore store(dir);
  const StudioConfig c = store.load();
  CHECK(c.studioRefused.rfind("config.json does not parse: ", 0) == 0);
  CHECK(c.studioAsRead == broken);
  CHECK(slurp(dir / "config.json") == broken);
  CHECK_FALSE(std::filesystem::exists(dir / "config.json.broken"));
  CHECK_FALSE(store.save(c));
  CHECK(studioEditRefusal(c) == c.studioRefused);   // no v0.1 edit clears it
  // Any other broken file is still kept aside as M6 did.
  spit(dir / "config.json", "{not json");
  CHECK(store.load().studioRefused == "");
  CHECK(std::filesystem::exists(dir / "config.json.broken"));
  std::filesystem::remove_all(dir);
}

TEST_CASE("M7 Gate F fixes (H6, Note 6): the recovery draft from config.v2.json carries that file's input trims as the migration keeps them") {
  const auto dir = fresh("rackbridge-test-config-draft-input-trims");
  ConfigStore store(dir);
  StudioConfig c = explicitStudio();
  c.studioRefused = "refused";
  InputTrim own;   // the refused file's own trim: another device's input, kept
  own.deviceUid = "ES8-UID";
  own.inputPort = "es8.in2";
  own.gain = 10.2;
  own.reference = "es8.out1";
  own.date = "2026-11-10";
  REQUIRE(putInputTrim(c, own));
  InputTrim stale = own;   // the refused file's trim of the backup's identity: the backup's replaces it
  stale.deviceUid = "FocusritePCIe-00001";
  stale.inputPort = "es8.in1";
  stale.gain = 9.0;
  REQUIRE(putInputTrim(c, stale));
  StudioConfig draft = store.migratedDraft(c);   // no config.v2.json: nothing invented, the refused file's own trims
  CHECK(draft.inputTrims.size() == 2);
  spit(dir / "config.v2.json", R"({"version":2,"deviceName":"Clarett 8Pre","es5Enabled":true,"inputTrims":[{"input":1,)"
                               R"("deviceUid":"FocusritePCIe-00001","gain":10.05,"offset":-0.002,"reference":"es8.out2",)"
                               R"("referenceScale":1.006,"referenceOffset":0.001,"checkMv":[0.4,-0.3],"date":"2026-11-03"}]})");
  const StudioConfig migrated = store.migratedDraft(StudioConfig{});
  REQUIRE(migrated.inputTrims.size() == 1);   // what the migration of that file keeps, by port and device identity
  draft = store.migratedDraft(c);
  REQUIRE(draft.inputTrims.size() == 2);
  const InputTrim* t = findInputTrim(draft, "FocusritePCIe-00001", "es8.in1");
  REQUIRE(t != nullptr);
  CHECK(t->input == 1);
  CHECK(t->gain == doctest::Approx(10.05));
  CHECK(t->offset == doctest::Approx(-0.002));
  CHECK(t->reference == "es8.out2");
  CHECK(t->referenceScale == doctest::Approx(1.006));
  CHECK(t->date == "2026-11-03");
  CHECK(findInputTrim(draft, "ES8-UID", "es8.in2") != nullptr);
  // Review of the Gate F fixes #1: the backup's trims are merged by device UID and port, never checked against the
  // refused studio (here a generic module named es8 whose inputs are 1 V at full scale: es8.in1's gain 10 would not fit).
  StudioConfig odd = c;
  odd.studio.modules[0].type = ModuleType::Generic;
  odd.studio.modules[0].outs.clear();
  odd.studio.modules[0].ins = {1, 2};
  odd.studio.modules[0].inVolts = 1.0;
  odd.inputTrims.clear();
  draft = store.migratedDraft(odd);
  REQUIRE(findInputTrim(draft, "FocusritePCIe-00001", "es8.in1") != nullptr);
  CHECK(findInputTrim(draft, "FocusritePCIe-00001", "es8.in1")->gain == doctest::Approx(10.05));
  std::filesystem::remove_all(dir);
}

TEST_CASE("M7 config store review fixes: the recovery draft carries no per-device correction (Opus Phase A #7)") {
  const auto dir = fresh("rackbridge-test-config-draft-trims");
  ConfigStore store(dir);
  StudioConfig c = explicitStudio();
  c.deviceTrimMs["dev1"] = 0.4;
  c.deviceBufferFrames["dev1"] = 128;   // Task 15b: keyed by the refused studio's ids too
  c.studioRefused = "refused";
  const StudioConfig draft = store.migratedDraft(c);
  CHECK(draft.deviceTrimMs.empty());
  CHECK(draft.deviceBufferFrames.empty());
  CHECK(draft.studioAsRead.empty());
  std::filesystem::remove_all(dir);
}

TEST_CASE("M7 config store batch B: save refuses a studio studioError refuses, for every caller (Codex batch B #2)") {
  const auto dir = fresh("rackbridge-test-config-invalid-legacy");
  const char* dup = R"({"version":2,"deviceName":"Clarett","es8OutDeviceChannels":[11,11,13,14,15,16,17,18],"inputsAllowed":true})";
  spit(dir / "config.json", dup);
  ConfigStore store(dir);
  StudioConfig c = store.load();
  REQUIRE(c.origin == StudioOrigin::Migrated);
  REQUIRE(c.studioRefused == "");
  REQUIRE_FALSE(studioError(c.studio).empty());   // v0.1 refused it at its start too
  c.inputsAllowed = false;                         // the input switch's save
  CHECK_FALSE(store.save(c));
  CHECK(slurp(dir / "config.json") == dup);        // the legacy file stays, and re-migrates at the next load
  CHECK_FALSE(std::filesystem::exists(dir / "config.v2.json"));
  // The v2 fields are what the writer serialises (syncMigratedStudio): an edit of them that mends the studio saves.
  c.es8OutDeviceChannels = {{11, 12, 13, 14, 15, 16, 17, 18}};
  CHECK(store.save(c));
  std::filesystem::remove_all(dir);
}

TEST_CASE("M7 config store batch B: a v2 ES-8 with inputs past its device survives a save and a reload (Codex batch B #1)") {
  const auto dir = fresh("rackbridge-test-config-v2-inputs");
  spit(dir / "config.json", R"({"version":2,"deviceName":"ES-8","es8OutDeviceChannels":[1,2,3,4,5,6,7,8]})");
  ConfigStore store(dir);
  StudioConfig c = store.load();
  const std::vector<DeviceFacts> es8{{"dev1", "ES8-UID", 16, 12, 0.0}};   // 12 inputs: ins 13-16 are past it
  CHECK(studioError(c.studio, es8) == "");
  c.trimMs = 2.0;
  REQUIRE(store.save(c));
  const StudioConfig back = store.load();
  CHECK(back.origin == StudioOrigin::Explicit);
  CHECK(back.studioRefused == "");
  CHECK(studioError(back.studio, es8) == "");
  std::filesystem::remove_all(dir);
}
