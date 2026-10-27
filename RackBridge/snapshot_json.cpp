#include "snapshot_json.h"

#include "nlohmann/json.hpp"

namespace rackbridge::plugin {

namespace {

using json = nlohmann::json;

json optionalString(const std::optional<std::string>& s) { return s ? json(*s) : json(nullptr); }

}  // namespace

std::string snapshotJson(const SnapshotData& s)
{
  json j;
  j["schema"] = 1;
  j["instanceId"] = s.instanceId;
  j["hostSampleRate"] = s.hostSampleRate;
  j["hostBlockSize"] = s.hostBlockSize;
  j["lastBlockFrames"] = s.lastBlockFrames;
  j["lastCycleOffset"] = s.lastCycleOffset;
  j["commandError"] = s.commandError.empty() ? json(nullptr) : json(s.commandError);

  json inst;
  inst["version"] = s.instance.version;
  inst["role"] = s.instance.role;
  inst["label"] = s.instance.label;
  inst["labelFollowsTrack"] = s.instance.labelFollowsTrack;
  inst["clock"] = {{"clockPort", optionalString(s.instance.clockPort)},
                   {"runPort", optionalString(s.instance.runPort)},
                   {"resetPort", optionalString(s.instance.resetPort)}};
  j["instance"] = std::move(inst);
  json errors = json::object();
  for (const auto& [signal, reason] : s.portErrors)
    errors[signal] = reason;
  j["portErrors"] = std::move(errors);

  const SnapshotData::Bridge& b = s.bridge;
  json bj;
  bj["state"] = b.state;
  bj["device"] = b.device;
  bj["error"] = b.error;
  bj["warning"] = b.warning;
  bj["sampleRate"] = b.sampleRate;
  bj["bufferFrames"] = b.bufferFrames;
  bj["generation"] = b.generation;
  bj["instances"] = b.instances;
  bj["clockOwner"] = b.clockOwner;
  bj["renderOrder"] = b.renderOrder;
  bj["late"] = b.late;
  bj["lateAnchors"] = b.lateAnchors;
  bj["dropped"] = b.dropped;
  bj["overloads"] = b.overloads;
  bj["badCycles"] = b.badCycles;
  bj["pushFailures"] = b.pushFailures;
  bj["zombies"] = b.zombies;
  bj["cycles"] = b.cycles;
  bj["rejected"] = b.rejected;
  bj["evicted"] = b.evicted;
  bj["restartRequested"] = b.restartRequested;
  bj["rewinds"] = b.rewinds;
  bj["registryRevision"] = b.registryRevision;
  if (b.lastEviction)
    bj["lastEviction"] = {{"port", b.lastEviction->port},
                          {"instanceId", b.lastEviction->instanceId},
                          {"label", b.lastEviction->label},
                          {"reason", b.lastEviction->reason}};
  else
    bj["lastEviction"] = nullptr;
  j["bridge"] = std::move(bj);

  j["config"] = {{"deviceName", s.config.deviceName}, {"es5Enabled", s.config.es5Enabled}, {"trimMs", s.config.trimMs}};

  json ports = json::array();
  for (const SnapshotData::Port& p : s.ports)
  {
    json e;
    e["id"] = p.id;
    if (p.owner)
      e["owner"] = {{"instanceId", p.owner->instanceId}, {"label", p.owner->label}, {"role", p.owner->role}, {"signal", p.owner->signal}};
    else
      e["owner"] = nullptr;
    e["reserved"] = optionalString(p.reserved);
    ports.push_back(std::move(e));
  }
  j["ports"] = std::move(ports);

  json devices = json::array();
  for (const auto& d : s.devices)
    devices.push_back(d);
  j["devices"] = std::move(devices);
  return j.dump(-1, ' ', false, json::error_handler_t::replace);
}

}  // namespace rackbridge::plugin
