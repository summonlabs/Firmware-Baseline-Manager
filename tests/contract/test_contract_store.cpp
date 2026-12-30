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
// The durable store: one writer, readers beside it, and one authoritative
// generation.

#include <atomic>
#include <fstream>
#include <iterator>
#include <thread>

#include "contract/world.hpp"

using namespace contract;

namespace {

StoreOptions options_for(const std::filesystem::path& directory) {
  StoreOptions options;
  options.directory = directory;
  options.create_if_missing = true;
  return options;
}

void commit_revision(DurableStore& store, std::uint64_t revision) {
  Snapshot next = store.snapshot();
  next.revision = Revision{revision};
  CHECK_OK(store.commit(std::move(next)));
}

std::string bytes_of(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
}

}  // namespace

FBM_TEST(a_lost_fence_is_not_an_empty_store) {
  const std::filesystem::path directory = scratch_directory("store-lost-fence");
  {
    auto store = DurableStore::open(options_for(directory));
    CHECK_OK(store);
    commit_revision(*store.value(), 1);
    commit_revision(*store.value(), 2);
  }
  const StorePaths paths = StorePaths::for_directory(directory);
  const std::string newest = bytes_of(paths.slot_file(1));
  std::filesystem::remove(paths.fence_file);
  CHECK_ERROR(DurableStore::open(options_for(directory)), ErrorCode::RecoveryInconsistentState);
  CHECK_ERROR(BaselineManager::open(manager_options(directory, true)),
              ErrorCode::RecoveryInconsistentState);
  CHECK(bytes_of(paths.slot_file(1)) == newest);
}

FBM_TEST(a_fence_that_cannot_be_read_is_not_a_missing_one) {
  const std::filesystem::path directory = scratch_directory("store-unreadable-fence");
  {
    auto store = DurableStore::open(options_for(directory));
    CHECK_OK(store);
    commit_revision(*store.value(), 1);
  }
  const StorePaths paths = StorePaths::for_directory(directory);
  std::filesystem::remove(paths.fence_file);
  std::filesystem::create_directory(paths.fence_file);
  CHECK_ERROR(DurableStore::open(options_for(directory)), ErrorCode::RecoveryInconsistentState);
}

FBM_TEST(an_inspection_beside_a_writer_reports_what_is_on_disk) {
  const std::filesystem::path directory = scratch_directory("store-inspected");
  const StorePaths paths = StorePaths::for_directory(directory);
  // The commits of a real writer, kept as the two files each of them publishes.
  struct Published {
    unsigned slot = 0;
    std::string record;
    std::string fence;
  };
  std::vector<Published> commits;
  {
    auto store = DurableStore::open(options_for(directory));
    CHECK_OK(store);
    Snapshot filled = store.value()->snapshot();
    for (int index = 0; index < 150; ++index) {
      HardwareObservation observation;
      observation.asset = AssetId{"node-" + std::to_string(index)};
      observation.id = ObservationId{observation.asset.value() + ".profile"};
      observation.evidence = EvidenceId{"ev-1"};
      observation.hardware = profile("gpu", "h100", 2u);
      observation.hardware_generation = HardwareGeneration{1};
      observation.sequence = ObservationSequence{1};
      observation.observed_at = base_time();
      observation.reporter = IncarnationId{1};
      CHECK_OK(filled.observations.record(observation));
    }
    for (std::uint64_t round = 1; round <= 60; ++round) {
      filled.revision = Revision{round};
      auto outcome = store.value()->commit(filled);
      CHECK_OK(outcome);
      commits.push_back(Published{outcome.value().slot,
                                  bytes_of(paths.slot_file(outcome.value().slot)),
                                  bytes_of(paths.fence_file)});
    }
  }
  // Published again in the same order, slot before fence, without the pauses of a
  // writer that also checks what it wrote.
  const auto publish_again = [&](const Published& commit) {
    const std::filesystem::path record = directory / "record.next";
    const std::filesystem::path fence = directory / "fence.next";
    return platform::write_file_flushed(record, commit.record).has_value() &&
           platform::write_file_flushed(fence, commit.fence).has_value() &&
           platform::atomic_replace(record, paths.slot_file(commit.slot)).has_value() &&
           platform::atomic_replace(fence, paths.fence_file).has_value();
  };
  bool written = publish_again(commits[0]) && publish_again(commits[1]);
  std::atomic<bool> stop{false};
  std::atomic<int> refused{0};
  const auto inspect = [&] {
    while (!stop.load()) {
      if (!DurableStore::inspect(directory).has_value()) {
        refused.fetch_add(1);
      }
    }
  };
  std::thread one(inspect);
  std::thread two(inspect);
  for (std::size_t index = 2; index < commits.size() && written; ++index) {
    written = publish_again(commits[index]);
  }
  stop.store(true);
  one.join();
  two.join();
  CHECK(written);
  CHECK_MSG(refused.load() == 0, refused.load() << " inspections were refused");
}

FBM_TEST(a_store_opened_without_the_lock_leaves_every_file_alone) {
  const std::filesystem::path directory = scratch_directory("store-unlocked");
  auto writer = DurableStore::open(options_for(directory));
  CHECK_OK(writer);
  commit_revision(*writer.value(), 1);
  const StorePaths paths = StorePaths::for_directory(directory);
  // What the writer has staged for its next commit.
  std::ofstream(paths.staging_file(1), std::ios::binary) << "staged";
  StoreOptions reading = options_for(directory);
  reading.take_writer_lock = false;
  auto reader = DurableStore::open(reading);
  CHECK_OK(reader);
  CHECK_EQ(reader.value()->snapshot().revision, Revision{1});
  CHECK_EQ(bytes_of(paths.staging_file(1)), std::string{"staged"});
  CHECK_OK(reader.value()->reload());
  CHECK_EQ(bytes_of(paths.staging_file(1)), std::string{"staged"});
  Snapshot next = reader.value()->snapshot();
  next.revision = Revision{9};
  CHECK_ERROR(reader.value()->commit(std::move(next)), ErrorCode::IoLockFailed);
  commit_revision(*writer.value(), 2);
  CHECK_EQ(DurableStore::open(reading).value()->snapshot().revision, Revision{2});
}

FBM_TEST(a_store_works_in_a_folder_of_any_name) {
  const std::filesystem::path directory =
      scratch_directory("store-names") / std::filesystem::path{u8"\u5009\u5eab-\u0416-\u00fc"};
  {
    auto manager = open_manager(directory);
    publish(*manager, draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")}));
  }
  auto manager = open_manager(directory);
  CHECK_EQ(manager->baselines().size(), std::size_t{1});
  CHECK_OK(DurableStore::inspect(directory));
}

FBM_TEST(the_published_digest_is_the_committed_one) {
  const std::filesystem::path directory = scratch_directory("store-digest");
  auto manager = open_manager(directory);
  publish(*manager, draft("gpu-all", {selector("gpu")}, {component("bmc", "2.4.1")}));
  auto report = DurableStore::inspect(directory);
  CHECK_OK(report);
  CHECK(report.value().digest == manager->published_digest());
  CHECK_EQ(report.value().commit_sequence, manager->commit_sequence());
}
