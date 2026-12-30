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
// Evidence: what is not established never becomes an answer, and eligibility looks
// at what a rollout or a rollback would leave behind.

#include <limits>

#include "contract/world.hpp"

using namespace contract;

namespace {

ConformanceVerdict ask(const BaselineManager& manager, const EvaluationRequest& request) {
  auto verdict = manager.evaluate(request);
  CHECK_OK(verdict);
  return verdict.value();
}

void observe(BaselineManager& manager, const char* asset, const char* name, const char* text,
             std::uint64_t sequence) {
  CHECK_OK(observe_component(manager, AssetId{asset}, name, version(text),
                             ObservationSequence{sequence}, base_time()));
}

void observe_hardware(BaselineManager& manager, const char* asset, const HardwareProfile& hardware,
                      std::uint64_t sequence = 1) {
  CHECK_OK(observe_profile(manager, AssetId{asset}, hardware, ObservationSequence{sequence},
                           base_time()));
}

}  // namespace

FBM_TEST(an_unobserved_revision_is_not_out_of_scope) {
  auto manager = open_manager(scratch_directory("evidence-revision"));
  HardwareSelector bounded = selector("gpu", "h100");
  bounded.minimum_revision = HardwareRevision{1};
  bounded.maximum_revision = HardwareRevision{4};
  publish(*manager, draft("gpu-train", {bounded}, {component("bmc", "2.4.1")}));
  observe_hardware(*manager, "node-01", profile("gpu", "h100", std::nullopt));
  const ConformanceVerdict open = ask(*manager, question("node-01"));
  CHECK_EQ(open.state, ConformanceState::Unknown);
  CHECK_EQ(open.reason_code_value, std::string{reason_code::kEvidenceMissing});
  // Another model is out of scope whatever its revision is.
  observe_hardware(*manager, "node-02", profile("gpu", "a100", std::nullopt));
  CHECK_EQ(ask(*manager, question("node-02")).state, ConformanceState::Unsupported);
}

FBM_TEST(a_later_baseline_that_may_apply_keeps_the_answer_open) {
  auto manager = open_manager(scratch_directory("evidence-later"));
  publish(*manager, draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")}));
  HardwareSelector bounded = selector("gpu");
  bounded.minimum_revision = HardwareRevision{3};
  const BaselineDraft next = draft("gpu-new", {bounded}, {component("bmc", "2.5.0")});
  CHECK_OK(manager->define_baseline(next, context_at(base_time())));
  publish(*manager, next);
  observe(*manager, "node-01", "bmc", "2.4.1", 2);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", std::nullopt));
  CHECK_EQ(ask(*manager, question("node-01")).state, ConformanceState::Unknown);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 2u), 3);
  CHECK_EQ(ask(*manager, question("node-01")).state, ConformanceState::Conformant);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 3u), 4);
  CHECK_EQ(ask(*manager, question("node-01")).state, ConformanceState::Drifted);
}

FBM_TEST(every_selector_of_a_baseline_names_its_class) {
  auto manager = open_manager(scratch_directory("evidence-class"));
  publish(*manager, draft("mixed", {selector("cpu", "epyc"), selector("gpu", "h100")},
                          {component("bmc", "2.4.1")}));
  observe_hardware(*manager, "node-01", profile("gpu", "a100", 1u));
  const ConformanceVerdict verdict = ask(*manager, question("node-01"));
  CHECK_EQ(verdict.state, ConformanceState::Unsupported);
  CHECK_EQ(verdict.reason_code_value, std::string{reason_code::kSelectorOutOfScope});
}

FBM_TEST(evidence_without_a_generation_is_accepted) {
  const std::filesystem::path directory = scratch_directory("evidence-generation");
  {
    auto manager = open_manager(directory);
    ObserveRequest request;
    request.now = base_time();
    request.evidence = EvidenceId{"ev-1"};
    request.asset = AssetId{"node-01"};
    request.sequence = ObservationSequence{1};
    request.has_hardware = true;
    request.hardware = profile("gpu", "h100", 2u);
    request.reporter = IncarnationId{1};
    CHECK_OK(manager->observe(request));
    request.has_hardware = false;
    request.has_component = true;
    request.component = FirmwareComponentId{"bmc"};
    CHECK_OK(manager->observe(request));
  }
  auto manager = open_manager(directory);
  const HardwareObservation* hardware = manager->snapshot().observations.profile(AssetId{"node-01"});
  REQUIRE(hardware != nullptr);
  CHECK(!hardware->hardware_generation.is_set());
}

FBM_TEST(every_valid_identity_can_be_observed_and_rolled_out) {
  auto manager = open_manager(scratch_directory("evidence-identity"));
  const Baseline baseline =
      publish(*manager, draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")}));
  const std::string asset(kMaxIdentifierBytes, 'n');
  observe_hardware(*manager, asset.c_str(), profile("gpu", "h100", 2u));
  observe(*manager, asset.c_str(), "bmc", "2.4.1", 2);
  CHECK_EQ(ask(*manager, question(asset.c_str())).state, ConformanceState::Conformant);
  const std::string cohort(kMaxIdentifierBytes, 'c');
  const Cohort authorized = authorized_cohort(*manager, cohort.c_str(), baseline, asset.c_str());
  CHECK(is_valid_identifier(authorized.plan.view()));
}

FBM_TEST(a_large_distance_keeps_its_sign) {
  auto manager = open_manager(scratch_directory("evidence-distance"));
  publish(*manager, draft("gpu-all", {selector("gpu")}, {component("bmc", "3.1.0")}));
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 2u));
  const auto delta = [&](const char* observed, std::uint64_t sequence) {
    observe(*manager, "node-01", "bmc", observed, sequence);
    const ConformanceVerdict verdict = ask(*manager, question("node-01"));
    REQUIRE(verdict.residuals.size() == 1u);
    CHECK_EQ(verdict.residuals.front().version_delta, verdict.components.front().version_delta);
    return verdict.residuals.front().version_delta;
  };
  CHECK_EQ(delta("3.0.9", 2), std::numeric_limits<std::int64_t>::max());
  CHECK_EQ(delta("1.0.0", 3), std::numeric_limits<std::int64_t>::max());
  CHECK_LT(delta("4.0.0", 4), std::int64_t{0});
}

FBM_TEST(a_rule_bound_to_an_unobserved_revision_is_undecided) {
  auto manager = open_manager(scratch_directory("evidence-rule"));
  BaselineDraft policy = draft("gpu-all", {selector("gpu")},
                               {component("bios", "2.0.0"), component("bmc", "2.4.1")});
  CompatibilityRule old_boards = rule("r-old-boards", "bmc", "2.4.0", "2.4.9");
  old_boards.when_maximum_revision = HardwareRevision{2};
  old_boards.requirement.component = FirmwareComponentId{"bios"};
  old_boards.requirement.versions = range("1.0.0", "1.9.9");
  CHECK_OK(policy.rules.add(old_boards));
  publish(*manager, policy);
  observe(*manager, "node-01", "bios", "2.0.0", 2);
  observe(*manager, "node-01", "bmc", "2.4.1", 3);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", std::nullopt));
  const ConformanceVerdict open = ask(*manager, question("node-01"));
  CHECK_EQ(open.state, ConformanceState::Unknown);
  CHECK_EQ(open.reason_code_value, std::string{reason_code::kRuleUnverifiable});
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 3u), 4);
  CHECK_EQ(ask(*manager, question("node-01")).state, ConformanceState::Conformant);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 2u), 5);
  CHECK_EQ(ask(*manager, question("node-01")).state, ConformanceState::Drifted);
}

FBM_TEST(rules_do_not_see_evidence_below_the_floor) {
  auto manager = open_manager(scratch_directory("evidence-floor"));
  BaselineDraft policy = draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")});
  CompatibilityRule nic = rule("r-nic", "bmc", "2.4.0", "2.4.9");
  nic.requirement.component = FirmwareComponentId{"nic"};
  nic.requirement.versions = range("1.0.0", "1.9.9");
  CHECK_OK(policy.rules.add(nic));
  publish(*manager, policy);
  observe(*manager, "node-01", "nic", "1.5.0", 3);
  observe(*manager, "node-01", "bmc", "2.4.1", 11);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 2u), 12);
  EvaluationRequest request = question("node-01");
  request.evidence_floor = ObservationSequence{10};
  const ConformanceVerdict verdict = ask(*manager, request);
  CHECK_EQ(verdict.state, ConformanceState::Blocked);
  CHECK_EQ(verdict.reason_code_value, std::string{reason_code::kEvidenceFloor});
}

FBM_TEST(a_rollback_is_not_decided_on_evidence_below_the_floor) {
  auto manager = open_manager(scratch_directory("evidence-rollback-floor"));
  publish(*manager, draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1", {"2.3.9"})}));
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 2u), 12);
  observe(*manager, "node-01", "bmc", "2.5.0", 3);
  EvaluationRequest request = question("node-01");
  request.requested_rollback_target = version("2.3.9");
  auto eligible = manager->rollback_eligibility(request);
  CHECK_OK(eligible);
  CHECK_EQ(eligible.value().eligibility, Eligibility::Eligible);
  request.evidence_floor = ObservationSequence{10};
  auto excluded = manager->rollback_eligibility(request);
  CHECK_OK(excluded);
  CHECK_EQ(excluded.value().eligibility, Eligibility::NotEligible);
  CHECK_EQ(excluded.value().reason_code_value, std::string{reason_code::kEvidenceFloor});
}

FBM_TEST(a_rollout_has_to_leave_a_compatible_combination) {
  auto manager = open_manager(scratch_directory("evidence-rollout"));
  BaselineDraft policy = draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")});
  CompatibilityRule boards = rule("r-boards", "bmc", "2.4.0", "2.4.9");
  boards.requirement.kind = RequirementKind::HardwareRevisionInRange;
  boards.requirement.minimum_revision = HardwareRevision{3};
  CHECK_OK(policy.rules.add(boards));
  publish(*manager, policy);
  observe(*manager, "node-01", "bmc", "2.3.9", 2);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 2u));
  auto refused = manager->rollout_eligibility(question("node-01"));
  CHECK_OK(refused);
  CHECK_EQ(refused.value().eligibility, Eligibility::NotEligible);
  CHECK_EQ(refused.value().reason_code_value, std::string{reason_code::kRuleViolated});
  CHECK(!refused.value().blockers.empty());
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 3u), 3);
  auto eligible = manager->rollout_eligibility(question("node-01"));
  CHECK_OK(eligible);
  CHECK_EQ(eligible.value().eligibility, Eligibility::Eligible);
}

FBM_TEST(a_rollout_into_an_undecidable_rule_is_undecided) {
  auto manager = open_manager(scratch_directory("evidence-rollout-open"));
  BaselineDraft policy = draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")});
  CompatibilityRule capability = rule("r-sriov", "bmc", "2.4.0", "2.4.9");
  capability.requirement.kind = RequirementKind::CapabilityPresent;
  capability.requirement.capability = CapabilityId{"sriov"};
  CHECK_OK(policy.rules.add(capability));
  publish(*manager, policy);
  observe(*manager, "node-01", "bmc", "2.3.9", 2);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 2u));
  auto undecided = manager->rollout_eligibility(question("node-01"));
  CHECK_OK(undecided);
  CHECK_EQ(undecided.value().eligibility, Eligibility::Unknown);
  CHECK_EQ(undecided.value().reason_code_value, std::string{reason_code::kRuleUnverifiable});
}

FBM_TEST(a_rollback_is_checked_for_every_component_it_moves) {
  auto manager = open_manager(scratch_directory("evidence-rollback-all"));
  BaselineDraft policy =
      draft("gpu-all", {selector("gpu")},
            {component("bios", "2.0.0", {"1.0.0"}), component("bmc", "2.0.0", {"1.0.0"})});
  CompatibilityRule boards = rule("r-boards", "bios", "1.0.0", "1.0.0");
  boards.requirement.kind = RequirementKind::HardwareRevisionInRange;
  boards.requirement.minimum_revision = HardwareRevision{3};
  CHECK_OK(policy.rules.add(boards));
  publish(*manager, policy);
  observe(*manager, "node-01", "bios", "2.5.0", 2);
  observe(*manager, "node-01", "bmc", "2.5.0", 3);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 2u));
  EvaluationRequest request = question("node-01");
  request.requested_rollback_target = version("1.0.0");
  auto refused = manager->rollback_eligibility(request);
  CHECK_OK(refused);
  CHECK_EQ(refused.value().eligibility, Eligibility::NotEligible);
  observe_hardware(*manager, "node-01", profile("gpu", "h100", 3u), 4);
  auto eligible = manager->rollback_eligibility(request);
  CHECK_OK(eligible);
  CHECK_EQ(eligible.value().eligibility, Eligibility::Eligible);
}
