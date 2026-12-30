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
// Policy: what a published baseline, a policy document and a freshness bound say.

#include "contract/world.hpp"
#include "summon/fbm/policy_document.hpp"

using namespace contract;

FBM_TEST(a_freshness_bound_of_zero_is_a_bound) {
  CHECK(!FreshnessBound::within(0u).is_unbounded());
  CHECK(FreshnessBound::within(0u).is_stale(at(10), at(10, 1)));
  CHECK(!FreshnessBound::within(0u).is_stale(at(10), at(10)));
  CHECK(!(FreshnessBound::within(0u) == FreshnessBound::unbounded()));

  auto manager = open_manager(scratch_directory("policy-zero"));
  publish(*manager, draft("gpu-train", {selector("gpu")},
                          {component("bmc", "2.4.1", {}, FreshnessBound::within(0u))}));
  CHECK_OK(observe_profile(*manager, AssetId{"node-01"}, profile("gpu", "h100", 2u),
                           ObservationSequence{1}, base_time()));
  CHECK_OK(observe_component(*manager, AssetId{"node-01"}, "bmc", version("2.4.1"),
                             ObservationSequence{2}, base_time()));
  auto now = manager->evaluate(question("node-01"));
  CHECK_OK(now);
  CHECK_EQ(now.value().state, ConformanceState::Conformant);
  auto later = manager->evaluate(question("node-01", at(1769904000ull + 86400ull * 700ull)));
  CHECK_OK(later);
  CHECK_EQ(later.value().state, ConformanceState::Unknown);
  CHECK_EQ(later.value().reason_code_value, std::string{reason_code::kEvidenceStale});
}

FBM_TEST(build_metadata_does_not_make_a_version_drift) {
  auto manager = open_manager(scratch_directory("policy-metadata"));
  publish(*manager, draft("gpu-train", {selector("gpu")}, {component("bmc", "2.4.1", {"2.3.9"})}));
  CHECK_OK(observe_profile(*manager, AssetId{"node-01"}, profile("gpu", "h100", 2u),
                           ObservationSequence{1}, base_time()));
  CHECK_OK(observe_component(*manager, AssetId{"node-01"}, "bmc", version("2.4.1+vendor.7"),
                             ObservationSequence{2}, base_time()));
  auto verdict = manager->evaluate(question("node-01"));
  CHECK_OK(verdict);
  CHECK_EQ(verdict.value().state, ConformanceState::Conformant);
  CHECK(component("bmc", "2.4.1", {"2.3.9"}).is_rollback_target(version("2.3.9+vendor.7")));
  CHECK(!component("bmc", "2.4.1").is_conformant(version("2.4.1-rc.1")));
}

namespace {

Baseline authored(const char* id, std::uint64_t generation, BaselineState state) {
  const BaselineDraft policy = draft(id, {selector("gpu")}, {component("bmc", "2.4.1")});
  Baseline out;
  out.id = policy.id;
  out.generation = BaselineGeneration{generation};
  out.revision = Revision{5};
  out.state = state;
  out.title = policy.title;
  out.selectors = policy.selectors;
  out.components = policy.components;
  out.gate = policy.gate;
  out.created_at = at(1000);
  if (state != BaselineState::Draft) {
    out.published_at = at(2000);
  }
  return out;
}

}  // namespace

FBM_TEST(applying_an_identical_document_again_changes_nothing) {
  auto manager = open_manager(scratch_directory("policy-again"));
  const PolicyDocument document{{authored("gpu-train", 3u, BaselineState::Published)}};
  CHECK_OK(manager->apply_policy_document(document, context_at(base_time())));
  const PolicyGeneration policy = manager->policy_generation();
  const CommitSequence sequence = manager->commit_sequence();
  const Digest digest = manager->published_digest();
  for (std::uint64_t round = 1; round < 4; ++round) {
    auto again = manager->apply_policy_document(document, context_at(at(1769904000ull + round)));
    CHECK_OK(again);
    CHECK_EQ(again.value().size(), std::size_t{1});
  }
  CHECK_EQ(manager->policy_generation(), policy);
  CHECK_EQ(manager->commit_sequence(), sequence);
  CHECK(manager->published_digest() == digest);

  // A change is a change, and so is a later generation of the same content.
  Baseline changed = document.baselines().front();
  changed.title = "other";
  CHECK_OK(manager->apply_policy_document(PolicyDocument{{changed}}, context_at(base_time())));
  CHECK_GT(manager->policy_generation(), policy);
  changed.generation = BaselineGeneration{9};
  CHECK_OK(manager->apply_policy_document(PolicyDocument{{changed}}, context_at(base_time())));
  CHECK_EQ(manager->baselines().front().generation, BaselineGeneration{9});
}

FBM_TEST(an_exported_policy_means_the_same_in_another_store) {
  auto source = open_manager(scratch_directory("policy-export-from"));
  publish(*source, draft("gpu-old", {selector("gpu")}, {component("bmc", "2.4.1")}));
  BaselineDraft next = draft("gpu-next", {selector("gpu")}, {component("bmc", "2.5.0")});
  CHECK_OK(source->define_baseline(next, context_at(base_time())));
  publish(*source, next);
  const auto authority = [](BaselineManager& manager) {
    auto found = manager.snapshot().baselines.authoritative(profile("gpu", "h100", 2u));
    CHECK_OK(found);
    REQUIRE(found.value() != nullptr);
    return found.value()->id.to_string() + "@" +
           std::to_string(found.value()->generation.value_or(0u));
  };
  CHECK_EQ(authority(*source), std::string{"gpu-next@2"});
  auto target = open_manager(scratch_directory("policy-export-to"));
  CHECK_OK(target->apply_policy_document(source->export_policy_document(), context_at(base_time())));
  CHECK_EQ(authority(*target), std::string{"gpu-next@2"});
}

FBM_TEST(a_policy_document_takes_effect_as_a_whole) {
  auto manager = open_manager(scratch_directory("policy-whole"));
  CHECK_OK(manager->apply_policy_document(
      PolicyDocument{{authored("z-old", 1u, BaselineState::Published)}}, context_at(base_time())));
  // The successor takes the generation the same document retires.
  auto applied = manager->apply_policy_document(
      PolicyDocument{{authored("a-next", 1u, BaselineState::Published),
                      authored("z-old", 1u, BaselineState::Retired)}},
      context_at(base_time()));
  CHECK_OK(applied);
  auto found = manager->snapshot().baselines.authoritative(profile("gpu", "h100", 2u));
  CHECK_OK(found);
  REQUIRE(found.value() != nullptr);
  CHECK_EQ(found.value()->id, BaselineId{"a-next"});
}

FBM_TEST(an_instant_before_the_store_was_created_can_be_evaluated) {
  const std::filesystem::path directory = scratch_directory("policy-instant");
  {
    auto manager = open_manager(directory, base_time());
    publish(*manager, draft("gpu-train", {selector("gpu")}, {component("bmc", "2.4.1")}));
  }
  auto earlier = BaselineManager::open(manager_options(directory, false, at(1000)));
  CHECK_OK(earlier);
  auto verdict = earlier.value()->evaluate(question("node-01", at(1000)));
  CHECK_OK(verdict);
  CHECK_OK(observe_profile(*earlier.value(), AssetId{"node-01"}, profile("gpu", "h100", 2u),
                           ObservationSequence{1}, at(1000)));
  CHECK_EQ(earlier.value()->snapshot().created_at, base_time());
  CHECK_EQ(earlier.value()->snapshot().updated_at, base_time());
}

FBM_TEST(a_published_baseline_decides_for_its_class) {
  auto manager = open_manager(scratch_directory("policy-plain"));
  publish(*manager, draft("gpu-train", {selector("gpu", "h100")}, {component("bmc", "2.4.1")}));
  CHECK_OK(observe_profile(*manager, AssetId{"node-01"}, profile("gpu", "h100", 2u),
                           ObservationSequence{1}, base_time()));
  CHECK_OK(observe_component(*manager, AssetId{"node-01"}, "bmc", version("2.4.2"),
                             ObservationSequence{2}, base_time()));
  auto verdict = manager->evaluate(question("node-01"));
  CHECK_OK(verdict);
  CHECK_EQ(verdict.value().state, ConformanceState::Drifted);
}
