// Copyright 2026 Summon Software Labs
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
// The command-line tool, in process and as the program itself.

#include <fstream>
#include <sstream>

#include "contract/world.hpp"
#include "summon/fbm/cli.hpp"
#include "summon/fbm/policy_document.hpp"

using namespace contract;

namespace {

struct Run {
  int code = -1;
  std::string out;
  std::string err;
};

Run fbm(const std::filesystem::path& store, std::vector<std::string> words) {
  std::vector<std::string> arguments{"--store", store.string()};
  arguments.insert(arguments.end(), words.begin(), words.end());
  std::ostringstream out;
  std::ostringstream err;
  Run run;
  run.code = run_cli(arguments, out, err);
  run.out = out.str();
  run.err = err.str();
  return run;
}

Run ok(const std::filesystem::path& store, std::vector<std::string> words) {
  const std::string command = words.front();
  Run run = fbm(store, std::move(words));
  CHECK_MSG(run.code == 0, command << " exited " << run.code << ": " << run.err);
  return run;
}

bool says(const std::string& text, const char* part) {
  return text.find(part) != std::string::npos;
}

std::filesystem::path write_text(const std::filesystem::path& path, const std::string& text) {
  std::ofstream(path, std::ios::binary) << text;
  return path;
}

std::string document(const char* id, BaselineState state) {
  const BaselineDraft policy = draft(id, {selector("gpu", "h100")}, {component("bmc", "2.4.0", {"2.3.9"})});
  Baseline baseline;
  baseline.id = policy.id;
  baseline.generation = BaselineGeneration{1};
  baseline.revision = Revision{1};
  baseline.state = state;
  baseline.title = policy.title;
  baseline.selectors = policy.selectors;
  baseline.components = policy.components;
  baseline.gate = policy.gate;
  baseline.created_at = base_time();
  if (state != BaselineState::Draft) {
    baseline.published_at = base_time();
  }
  return PolicyDocument{{baseline}}.canonical_bytes();
}

std::vector<std::string> with_gates(std::vector<std::string> words, const std::string& state) {
  int generation = 7;
  for (const char* gate : {"capacity", "dependency", "maintenance", "topology"}) {
    words.push_back(std::string{"--"} + gate);
    words.push_back(state);
    words.push_back(std::string{"--"} + gate + "-generation");
    words.push_back(std::to_string(generation++));
  }
  return words;
}

// A store with one conformant asset in one authorized cohort.
std::filesystem::path staged_store(const std::string& name) {
  const std::filesystem::path scratch = scratch_directory(name);
  const std::filesystem::path store = scratch / "fleet";
  ok(store, {"init"});
  ok(store, {"policy", "apply", "--file",
             write_text(scratch / "policy.json", document("gpu-h100-train", BaselineState::Published))
                 .string()});
  ok(store, {"observe", "--asset", "node-01", "--evidence", "ev-1", "--sequence", "1",
             "--generation", "1", "--hardware-class", "gpu", "--model", "h100", "--revision", "2"});
  ok(store, {"observe", "--asset", "node-01", "--evidence", "ev-2", "--sequence", "2",
             "--generation", "1", "--component", "bmc", "--version", "2.4.0"});
  ok(store, {"cohort", "create", "--id", "wave-1", "--baseline", "gpu-h100-train", "--generation",
             "1", "--asset", "node-01"});
  ok(store, {"cohort", "authorize", "--id", "wave-1", "--revision", "1"});
  return store;
}

}  // namespace

FBM_TEST(the_worked_example_of_the_readme_runs) {
  const std::filesystem::path scratch = scratch_directory("tool-readme");
  const std::filesystem::path fleet = scratch / "fleet";
  const std::string file =
      write_text(scratch / "baseline.json", document("gpu-h100-train", BaselineState::Draft)).string();
  ok(fleet, {"init"});
  ok(fleet, {"baseline", "define", "--file", file});
  ok(fleet, {"baseline", "list"});
  ok(fleet, {"baseline", "publish", "gpu-h100-train", "--generation", "1"});
  ok(fleet, {"observe", "--asset", "node-01", "--evidence", "ev-profile-1", "--sequence", "1",
             "--hardware-class", "gpu", "--model", "h100", "--revision", "2"});
  ok(fleet, {"observe", "--asset", "node-01", "--evidence", "ev-bmc-1", "--sequence", "2",
             "--component", "bmc", "--version", "2.4.0"});
  CHECK(says(ok(fleet, {"evaluate", "--asset", "node-01"}).out, "state: conformant"));
  ok(fleet, {"drift", "--asset", "node-01"});
  ok(fleet, {"explain", "--asset", "node-01"});
  ok(fleet, {"exception", "add", "--id", "exc-1", "--hardware-class", "gpu", "--asset", "node-01",
             "--component", "bmc", "--reason", "vendor field notice", "--approval", "approval-7",
             "--expires-at", "2026-03-01T00:00:00.000000000Z"});
  ok(fleet, {"cohort", "create", "--id", "wave-1", "--baseline", "gpu-h100-train", "--generation",
             "1", "--asset", "node-01"});
  ok(fleet, {"cohort", "authorize", "--id", "wave-1", "--revision", "1"});
  ok(fleet, with_gates({"cohort", "promote", "--id", "wave-1", "--revision", "2"}, "open"));
  ok(fleet, {"authorize", "rollout", "--id", "wave-1", "--revision", "3", "--request", "req-1"});
  ok(fleet, with_gates({"rollout-eligibility", "--asset", "node-01"}, "open"));
  ok(fleet, with_gates({"rollback-eligibility", "--asset", "node-01", "--target", "2.3.9"}, "open"));
  ok(fleet, {"status"});
  ok(fleet, {"verify"});
}

FBM_TEST(a_repeated_observation_is_a_replay) {
  const std::filesystem::path store = staged_store("tool-replay");
  const std::string instant = "2027-01-01T00:00:00.000000000Z";
  const std::vector<std::string> hardware{"--at", instant, "observe", "--asset", "node-02",
                                          "--evidence", "ev-1", "--sequence", "1", "--generation",
                                          "1", "--hardware-class", "gpu", "--model", "h100"};
  const std::vector<std::string> firmware{"--at", instant, "observe", "--asset", "node-02",
                                          "--evidence", "ev-2", "--sequence", "2", "--generation",
                                          "1", "--component", "bmc", "--version", "2.4.0"};
  for (const std::vector<std::string>& command : {hardware, firmware}) {
    CHECK(says(ok(store, command).out, "recorded"));
    CHECK(says(ok(store, command).out, "idempotent_replay"));
  }
  // The same sequence with other evidence stays a conflict.
  std::vector<std::string> other = firmware;
  other.back() = "2.4.7";
  const Run conflict = fbm(store, other);
  CHECK_EQ(conflict.code, 1);
  CHECK(says(conflict.err, "evidence_conflicting"));
}

FBM_TEST(a_promotion_obeys_the_facility_gates) {
  const std::filesystem::path store = staged_store("tool-gates");
  const std::vector<std::string> promote{"cohort", "promote", "--id", "wave-1", "--revision", "2"};
  for (const char* state : {"closed", "unknown"}) {
    const Run refused = fbm(store, with_gates(promote, state));
    CHECK_EQ(refused.code, 1);
    CHECK(says(refused.err, "policy_gate_not_satisfied"));
  }
  CHECK_EQ(fbm(store, promote).code, 1);  // a gate nobody stated is not open
  CHECK(says(ok(store, with_gates(promote, "open")).out, "active"));
}

FBM_TEST(a_token_file_is_compared_in_full) {
  const std::filesystem::path store = staged_store("tool-token");
  const std::filesystem::path scratch = store.parent_path();
  const Run granted = ok(store, {"authorize", "rollout", "--id", "wave-1", "--revision", "2",
                                 "--request", "req-1"});
  std::string token = field_of(granted.out, "token");
  const std::vector<std::string> verify{"token", "verify", "--scope", "cohort/wave-1/rollout",
                                        "--plan", "wave-1.plan", "--token",
                                        (scratch / "token.json").string()};
  write_text(scratch / "token.json", token);
  ok(store, verify);
  const std::string stated = "\"baseline\":\"gpu-h100-train\"";
  const std::size_t position = token.find(stated);
  REQUIRE(position != std::string::npos);
  write_text(scratch / "token.json",
             token.replace(position, stated.size(), "\"baseline\":\"somebody-elses\""));
  const Run forged = fbm(store, verify);
  CHECK_EQ(forged.code, 1);
  CHECK(says(forged.err, "authority_not_authorized"));
}

FBM_TEST(the_program_takes_text_in_any_script) {
  const std::filesystem::path scratch = scratch_directory("tool-script");
  const std::string store = "fleet-\xE5\x80\x89\xE5\xBA\xAB";
  const std::string reason = "sp\xC3\xA4te Lieferung \xD0\x96 \xE5\x80\x89";
  const std::string file =
      write_text(scratch / "policy.json", document("gpu-h100-train", BaselineState::Published)).string();
  const auto program = [&](std::vector<std::string> words, const char* tag) {
    std::vector<std::string> arguments{"--store", store};
    arguments.insert(arguments.end(), words.begin(), words.end());
    const ToolRun run = run_tool(FBM_CLI_PATH, arguments, scratch, tag);
    CHECK_MSG(run.exit_code == 0, tag << " exited " << run.exit_code << ": " << run.standard_error);
    return run.standard_output;
  };
  program({"init"}, "init");
  program({"policy", "apply", "--file", file}, "apply");
  program({"exception", "add", "--id", "exc-1", "--hardware-class", "gpu", "--reason", reason,
           "--approval", "approval-7", "--expires", "never"}, "add");
  CHECK(program({"--json", "exception", "list"}, "list").find(reason) != std::string::npos);
  CHECK(std::filesystem::is_directory(scratch / std::filesystem::path{u8"fleet-\u5009\u5eab"}));
}
