// Copyright 2026 Dao Browser Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "dao/browser/mcp/dao_mcp_service.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "dao/browser/mcp/dao_mcp_transport.h"

#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "base/check.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/memory/raw_ptr.h"
#include "base/path_service.h"
#include "base/posix/eintr_wrapper.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/process/process_handle.h"
#include "base/run_loop.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "base/test/run_until.h"
#include "base/test/simple_test_tick_clock.h"
#include "base/test/test_future.h"
#include "base/threading/sequence_bound.h"
#include "base/threading/thread_restrictions.h"
#include "base/values.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/delete_profile_helper.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_metrics.h"
#include "chrome/browser/profiles/profile_test_util.h"
#include "chrome/browser/profiles/profiles_state.h"
#include "chrome/browser/ui/browser_tabstrip.h"
#include "chrome/browser/ui/browser_window.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface_iterator.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/common/chrome_paths.h"
#include "chrome/test/base/in_process_browser_test.h"
#include "chrome/test/base/ui_test_utils.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/web_contents.h"
#include "content/public/test/browser_test.h"
#include "content/public/test/browser_test_utils.h"
#include "dao/browser/agent/dao_agent_lock_tab_helper.h"
#include "dao/browser/agent/dao_agent_skill_service.h"
#include "dao/browser/agent/dao_agent_skill_service_factory.h"
#include "dao/browser/agent_space/dao_agent_space.h"
#include "dao/browser/agent_space/dao_agent_space_service.h"
#include "dao/browser/automation/dao_agent_lease_manager.h"
#include "dao/browser/dao_pref_names.h"
#include "dao/browser/mcp/dao_mcp_protocol.h"
#include "dao/browser/mcp/dao_mcp_runtime_files.h"
#include "dao/browser/strings/grit/dao_strings.h"
#include "dao/browser/ui/views/dao_address_bar_view.h"
#include "dao/browser/ui/views/dao_agent_cursor_view.h"
#include "dao/browser/ui/views/dao_mcp_control_banner_view.h"
#include "dao/browser/ui/views/dao_tab_identity.h"
#include "dao/browser/ui/views/little_dao/dao_little_dao_controller.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/base/base_window.h"
#include "ui/base/hit_test.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/events/event.h"
#include "ui/views/controls/button/md_text_button.h"
#include "ui/views/controls/label.h"
#include "ui/views/test/button_test_api.h"

namespace dao {
namespace {

constexpr char kSavedSkillMd[] =
    "---\nname: Publishing\ndescription: Save a publishing workflow\n---\n"
    "Save the draft before publishing.\n";

base::DictValue SaveSkillArguments(std::string host = "example.com") {
  return base::DictValue()
      .Set("skill_id", "publishing")
      .Set("skill_md", kSavedSkillMd)
      .Set("host", std::move(host));
}

base::FilePath SavedSkillPath(Profile* profile, std::string host) {
  auto path = profile->GetPath().AppendASCII("DaoAgentSkills/user");
  path = host.empty() ? path.AppendASCII("global")
                      : path.AppendASCII("hosts").AppendASCII(host);
  return path.AppendASCII("publishing/SKILL.md");
}

bool HasDescendantLabelText(views::View* root, std::u16string_view text) {
  if (!root) {
    return false;
  }
  if (auto* label = views::AsViewClass<views::Label>(root);
      label && label->GetText() == text) {
    return true;
  }
  return std::ranges::any_of(root->children(), [text](views::View* child) {
    return HasDescendantLabelText(child, text);
  });
}

void ClickButton(views::Button* button) {
  ui::MouseEvent event(ui::EventType::kMousePressed, gfx::Point(), gfx::Point(),
                       base::TimeTicks::Now(), ui::EF_NONE,
                       ui::EF_LEFT_MOUSE_BUTTON);
  views::test::ButtonTestApi(button).NotifyClick(event);
}

class DaoMcpProtocolTest : public testing::Test {};

TEST_F(DaoMcpProtocolTest, ParsesVersionedRequest) {
  auto parsed = ParseDaoMcpRequestLine(
      R"({"version":1,"id":"request-1","method":"tools/list","params":{}})");

  ASSERT_TRUE(parsed.has_value()) << parsed.error().error.message;
  EXPECT_EQ("request-1", parsed->id);
  EXPECT_EQ("tools/list", parsed->method);
  EXPECT_TRUE(parsed->params.empty());
}

TEST_F(DaoMcpProtocolTest, AcceptsCancellationNotificationWithoutId) {
  auto parsed = ParseDaoMcpRequestLine(
      R"({"version":1,"method":"tools/cancel","params":{"request_id":"call-1"}})");

  ASSERT_TRUE(parsed.has_value()) << parsed.error().error.message;
  EXPECT_FALSE(parsed->id.has_value());
  EXPECT_EQ("tools/cancel", parsed->method);
  EXPECT_EQ("call-1", *parsed->params.FindString("request_id"));
}

TEST_F(DaoMcpProtocolTest, RejectsMalformedJson) {
  auto parsed = ParseDaoMcpRequestLine("{");

  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(DaoToolErrorCode::kInvalidArgument, parsed.error().error.code);
}

TEST_F(DaoMcpProtocolTest, RejectsUnsupportedVersion) {
  auto parsed = ParseDaoMcpRequestLine(
      R"({"version":2,"id":"request-1","method":"tools/list","params":{}})");

  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(DaoToolErrorCode::kIpcVersionUnsupported,
            parsed.error().error.code);
  EXPECT_EQ("request-1", parsed.error().id);
}

TEST_F(DaoMcpProtocolTest, PreservesValidIdForMalformedEnvelope) {
  auto parsed = ParseDaoMcpRequestLine(
      R"({"version":1,"id":"request-1","method":[],"params":{}})");

  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(DaoToolErrorCode::kInvalidArgument, parsed.error().error.code);
  EXPECT_EQ("request-1", parsed.error().id);
}

TEST_F(DaoMcpProtocolTest, BoundsRequestId) {
  const std::string maximum_id(kDaoMcpMaxRequestIdBytes, 'i');
  std::string maximum_line = R"({"version":1,"id":")" + maximum_id +
                             R"(","method":"tools/list","params":{}})";
  auto accepted = ParseDaoMcpRequestLine(maximum_line);
  ASSERT_TRUE(accepted.has_value()) << accepted.error().error.message;
  EXPECT_EQ(maximum_id, accepted->id);

  const std::string oversized_id(kDaoMcpMaxRequestIdBytes + 1, 'i');
  std::string oversized_line = R"({"version":1,"id":")" + oversized_id +
                               R"(","method":"tools/list","params":{}})";
  auto rejected = ParseDaoMcpRequestLine(oversized_line);
  ASSERT_FALSE(rejected.has_value());
  EXPECT_FALSE(rejected.error().id);
}

TEST_F(DaoMcpProtocolTest, RejectsLineOverEightMiB) {
  std::string oversized(kDaoMcpMaxLineBytes + 1, ' ');

  auto parsed = ParseDaoMcpRequestLine(oversized);

  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(DaoToolErrorCode::kInvalidArgument, parsed.error().error.code);
}

TEST_F(DaoMcpProtocolTest, AcceptsExactEightMiBLine) {
  const std::string prefix =
      R"({"version":1,"id":"request-1","method":"tools/list","params":{"padding":")";
  const std::string suffix = R"("}})";
  ASSERT_LT(prefix.size() + suffix.size(), kDaoMcpMaxLineBytes);
  std::string exact = prefix;
  exact.append(kDaoMcpMaxLineBytes - prefix.size() - suffix.size(), 'a');
  exact.append(suffix);

  auto parsed = ParseDaoMcpRequestLine(exact);

  ASSERT_TRUE(parsed.has_value()) << parsed.error().error.message;
  EXPECT_EQ(kDaoMcpMaxLineBytes, exact.size());
}

TEST_F(DaoMcpProtocolTest, SerializesMatchingResponseIdAndNewline) {
  std::string serialized = SerializeDaoMcpSuccessResponse(
      "request-1", base::DictValue().Set("ready", true));

  ASSERT_FALSE(serialized.empty());
  EXPECT_EQ('\n', serialized.back());
  auto parsed = base::JSONReader::Read(
      serialized.substr(0, serialized.size() - 1), base::JSON_PARSE_RFC);
  ASSERT_TRUE(parsed);
  ASSERT_TRUE(parsed->is_dict());
  const base::DictValue& response = parsed->GetDict();
  EXPECT_EQ(kDaoMcpIpcVersion, response.FindInt("version"));
  EXPECT_EQ("request-1", *response.FindString("id"));
  const base::DictValue* result = response.FindDict("result");
  ASSERT_TRUE(result);
  EXPECT_EQ(true, result->FindBool("ready"));
}

class DaoMcpRuntimeFilesTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(temp_dir_.CreateUniqueTempDir()); }

  base::ScopedTempDir temp_dir_;
};

base::ScopedFD BindUnixSocket(const base::FilePath& path) {
  base::ScopedFD socket_fd(socket(AF_UNIX, SOCK_STREAM, 0));
  if (!socket_fd.is_valid()) {
    ADD_FAILURE() << "Could not create Unix socket";
    return {};
  }
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  if (path.value().size() >= sizeof(address.sun_path)) {
    ADD_FAILURE() << "Unix socket path is too long";
    return {};
  }
  base::span(address.sun_path).copy_prefix_from(path.value());
  if (bind(socket_fd.get(), reinterpret_cast<sockaddr*>(&address),
           sizeof(address)) != 0 ||
      listen(socket_fd.get(), 1) != 0) {
    ADD_FAILURE() << "Could not bind Unix socket";
    return {};
  }
  return socket_fd;
}

TEST_F(DaoMcpRuntimeFilesTest, CreatesOwnerOnlyRuntimeFiles) {
  auto files = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      temp_dir_.GetPath(), base::GetCurrentProcId());
  ASSERT_TRUE(files->Prepare().has_value());
  base::ScopedFD socket_fd = BindUnixSocket(files->socket_path());
  ASSERT_TRUE(socket_fd.is_valid());
  ASSERT_TRUE(files->CaptureBoundSocket().has_value());
  ASSERT_TRUE(files->Publish().has_value());

  int directory_mode = 0;
  int socket_mode = 0;
  int metadata_mode = 0;
  ASSERT_TRUE(
      base::GetPosixFilePermissions(files->runtime_dir(), &directory_mode));
  ASSERT_TRUE(
      base::GetPosixFilePermissions(files->socket_path(), &socket_mode));
  ASSERT_TRUE(
      base::GetPosixFilePermissions(files->metadata_path(), &metadata_mode));
  EXPECT_EQ(0700, directory_mode & 0777);
  EXPECT_EQ(0600, socket_mode & 0777);
  EXPECT_EQ(0600, metadata_mode & 0777);
}

TEST_F(DaoMcpRuntimeFilesTest, RotatesTwoHundredFiftySixBitNonce) {
  auto files = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      temp_dir_.GetPath(), base::GetCurrentProcId());
  ASSERT_TRUE(files->Prepare().has_value());
  const std::string first_nonce = files->nonce();
  files->Cleanup();
  ASSERT_TRUE(files->Prepare().has_value());

  EXPECT_EQ(64u, first_nonce.size());
  EXPECT_EQ(64u, files->nonce().size());
  EXPECT_NE(first_nonce, files->nonce());
}

TEST_F(DaoMcpRuntimeFilesTest, PublishesVersionedMetadataAtomically) {
  auto files = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      temp_dir_.GetPath(), base::GetCurrentProcId());
  ASSERT_TRUE(files->Prepare().has_value());
  base::ScopedFD socket_fd = BindUnixSocket(files->socket_path());
  ASSERT_TRUE(socket_fd.is_valid());
  ASSERT_TRUE(files->CaptureBoundSocket().has_value());
  ASSERT_TRUE(files->Publish().has_value());

  std::string contents;
  ASSERT_TRUE(base::ReadFileToString(files->metadata_path(), &contents));
  auto parsed = base::JSONReader::Read(contents, base::JSON_PARSE_RFC);
  ASSERT_TRUE(parsed);
  ASSERT_TRUE(parsed->is_dict());
  const base::DictValue& metadata = parsed->GetDict();
  EXPECT_EQ(kDaoMcpIpcVersion, metadata.FindInt("version"));
  EXPECT_EQ(files->socket_path().value(), *metadata.FindString("socket_path"));
  EXPECT_EQ(base::GetCurrentProcId(), metadata.FindInt("browser_pid"));
  EXPECT_EQ(files->nonce(), *metadata.FindString("nonce"));
}

TEST_F(DaoMcpRuntimeFilesTest, CleanupRemovesEndpointAndMetadata) {
  auto files = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      temp_dir_.GetPath(), base::GetCurrentProcId());
  ASSERT_TRUE(files->Prepare().has_value());
  base::ScopedFD socket_fd = BindUnixSocket(files->socket_path());
  ASSERT_TRUE(socket_fd.is_valid());
  ASSERT_TRUE(files->CaptureBoundSocket().has_value());
  ASSERT_TRUE(files->Publish().has_value());

  files->Cleanup();

  EXPECT_FALSE(base::PathExists(files->socket_path()));
  EXPECT_FALSE(base::PathExists(files->metadata_path()));
}

TEST_F(DaoMcpRuntimeFilesTest, RejectsSymlinkedRuntimeDirectory) {
  const base::FilePath target = temp_dir_.GetPath().AppendASCII("target");
  ASSERT_TRUE(base::CreateDirectory(target));
  ASSERT_EQ(0, symlink(target.value().c_str(),
                       temp_dir_.GetPath().AppendASCII("MCP").value().c_str()));
  auto files = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      temp_dir_.GetPath(), base::GetCurrentProcId());

  EXPECT_FALSE(files->Prepare().has_value());
  EXPECT_TRUE(base::DirectoryExists(target));
}

TEST_F(DaoMcpRuntimeFilesTest, RejectsRegularSocketLeaf) {
  auto files = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      temp_dir_.GetPath(), base::GetCurrentProcId());
  ASSERT_TRUE(files->Prepare().has_value());
  ASSERT_TRUE(base::WriteFile(files->socket_path(), "not-a-socket"));

  EXPECT_FALSE(files->CaptureBoundSocket().has_value());
  EXPECT_FALSE(files->Publish().has_value());
}

TEST_F(DaoMcpRuntimeFilesTest, RejectsSocketSwapAfterCapture) {
  auto files = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      temp_dir_.GetPath(), base::GetCurrentProcId());
  ASSERT_TRUE(files->Prepare().has_value());
  base::ScopedFD original_socket = BindUnixSocket(files->socket_path());
  ASSERT_TRUE(original_socket.is_valid());
  ASSERT_TRUE(files->CaptureBoundSocket().has_value());
  const base::FilePath displaced =
      files->runtime_dir().AppendASCII("displaced.sock");
  ASSERT_EQ(0, rename(files->socket_path().value().c_str(),
                      displaced.value().c_str()));
  base::ScopedFD replacement_socket = BindUnixSocket(files->socket_path());
  ASSERT_TRUE(replacement_socket.is_valid());

  EXPECT_FALSE(files->Publish().has_value());
  EXPECT_FALSE(base::PathExists(files->metadata_path()));
}

class BlockingMcpClient {
 public:
  explicit BlockingMcpClient(std::string socket_path)
      : socket_path_(std::move(socket_path)) {}

  ~BlockingMcpClient() { Disconnect(); }

  bool Connect() {
    socket_fd_.reset(socket(AF_UNIX, SOCK_STREAM, 0));
    if (!socket_fd_.is_valid()) {
      return false;
    }
    sockaddr_un address = {};
    address.sun_family = AF_UNIX;
    if (socket_path_.size() >= sizeof(address.sun_path)) {
      return false;
    }
    base::span(address.sun_path).copy_prefix_from(socket_path_);
    return HANDLE_EINTR(connect(socket_fd_.get(),
                                reinterpret_cast<sockaddr*>(&address),
                                sizeof(address))) == 0;
  }

  bool Send(std::string serialized) {
    size_t written = 0;
    while (written < serialized.size()) {
      const base::span<const uint8_t> remaining =
          base::as_byte_span(serialized).subspan(written);
      const ssize_t result = HANDLE_EINTR(send(
          socket_fd_.get(), remaining.data(), remaining.size(), MSG_NOSIGNAL));
      if (result <= 0) {
        return false;
      }
      written += static_cast<size_t>(result);
    }
    return true;
  }

  void SendAndSignal(std::string serialized, base::WaitableEvent* done) {
    Send(std::move(serialized));
    done->Signal();
  }

  std::optional<std::string> ReadChunk() {
    std::array<char, 4096> buffer;
    const ssize_t result =
        HANDLE_EINTR(read(socket_fd_.get(), buffer.data(), buffer.size()));
    if (result <= 0) {
      return std::nullopt;
    }
    return std::string(buffer.data(), static_cast<size_t>(result));
  }

  bool SetReceiveBufferSize(int32_t size) {
    return setsockopt(socket_fd_.get(), SOL_SOCKET, SO_RCVBUF, &size,
                      sizeof(size)) == 0;
  }

  void Disconnect() {
    if (socket_fd_.is_valid()) {
      shutdown(socket_fd_.get(), SHUT_RDWR);
      socket_fd_.reset();
    }
  }

 private:
  std::string socket_path_;
  base::ScopedFD socket_fd_;
};

class TestMcpClient {
 public:
  explicit TestMcpClient(std::string socket_path)
      : client_(base::ThreadPool::CreateSequencedTaskRunner(
                    {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
                     base::TaskShutdownBehavior::BLOCK_SHUTDOWN}),
                std::move(socket_path)) {}

  ~TestMcpClient() {
    Disconnect();
    client_.Reset();
  }

  bool Connect() {
    base::test::TestFuture<bool> connected;
    client_.AsyncCall(&BlockingMcpClient::Connect)
        .Then(connected.GetCallback());
    return connected.Get();
  }

  bool Send(base::DictValue request) {
    std::string serialized;
    if (!base::JSONWriter::Write(request, &serialized)) {
      return false;
    }
    serialized.push_back('\n');
    return SendRaw(std::move(serialized));
  }

  bool SendBatch(std::vector<base::DictValue> requests) {
    std::string serialized;
    for (base::DictValue& request : requests) {
      std::string line;
      if (!base::JSONWriter::Write(request, &line)) {
        return false;
      }
      serialized.append(line);
      serialized.push_back('\n');
    }
    return SendRaw(std::move(serialized));
  }

  bool SetReceiveBufferSize(int32_t size) {
    base::test::TestFuture<bool> configured;
    client_.AsyncCall(&BlockingMcpClient::SetReceiveBufferSize)
        .WithArgs(size)
        .Then(configured.GetCallback());
    return configured.Get();
  }

  void SendRawWhileBlockingUi(std::string serialized) {
    base::WaitableEvent done;
    client_.AsyncCall(&BlockingMcpClient::SendAndSignal)
        .WithArgs(std::move(serialized), base::Unretained(&done));
    base::ScopedAllowBaseSyncPrimitivesForTesting allow_sync;
    done.Wait();
  }

  size_t last_read_line_bytes() const { return last_read_line_bytes_; }

  void Disconnect() {
    if (!client_.is_null()) {
      base::test::TestFuture<void> disconnected;
      client_.AsyncCall(&BlockingMcpClient::Disconnect)
          .Then(disconnected.GetCallback());
      EXPECT_TRUE(disconnected.Wait());
    }
  }

 private:
  bool SendRaw(std::string serialized) {
    base::test::TestFuture<bool> sent;
    client_.AsyncCall(&BlockingMcpClient::Send)
        .WithArgs(std::move(serialized))
        .Then(sent.GetCallback());
    return sent.Get();
  }

 public:
  std::optional<base::DictValue> Read() {
    while (true) {
      const size_t newline = received_.find('\n');
      if (newline != std::string::npos) {
        std::string line = received_.substr(0, newline);
        received_.erase(0, newline + 1);
        last_read_line_bytes_ = line.size() + 1;
        std::optional<base::Value> parsed =
            base::JSONReader::Read(line, base::JSON_PARSE_RFC);
        if (!parsed || !parsed->is_dict()) {
          return std::nullopt;
        }
        return std::move(*parsed).TakeDict();
      }

      base::test::TestFuture<std::optional<std::string>> read;
      client_.AsyncCall(&BlockingMcpClient::ReadChunk).Then(read.GetCallback());
      std::optional<std::string> chunk = read.Take();
      if (!chunk) {
        return std::nullopt;
      }
      received_.append(*chunk);
    }
  }

 private:
  base::SequenceBound<BlockingMcpClient> client_;
  std::string received_;
  size_t last_read_line_bytes_ = 0;
};

class BlockingPackagedHelper {
 public:
  ~BlockingPackagedHelper() {
    CloseInput();
    if (process_.IsValid()) {
      process_.Terminate(/*exit_code=*/1, /*wait=*/true);
    }
  }

  bool Start(base::FilePath helper_path, base::FilePath user_data_dir) {
    base::ScopedFD child_stdin;
    base::ScopedFD parent_stdin;
    base::ScopedFD parent_stdout;
    base::ScopedFD child_stdout;
    base::ScopedFD parent_stderr;
    base::ScopedFD child_stderr;
    if (!base::CreatePipe(&child_stdin, &parent_stdin) ||
        !base::CreatePipe(&parent_stdout, &child_stdout) ||
        !base::CreatePipe(&parent_stderr, &child_stderr)) {
      return false;
    }

    base::CommandLine command(helper_path);
    command.AppendSwitchPath("user-data-dir", user_data_dir);
    base::LaunchOptions options;
    options.fds_to_remap.emplace_back(child_stdin.get(), STDIN_FILENO);
    options.fds_to_remap.emplace_back(child_stdout.get(), STDOUT_FILENO);
    options.fds_to_remap.emplace_back(child_stderr.get(), STDERR_FILENO);
    process_ = base::LaunchProcess(command, options);
    if (!process_.IsValid()) {
      return false;
    }
    stdin_ = std::move(parent_stdin);
    stdout_ = std::move(parent_stdout);
    stderr_ = std::move(parent_stderr);
    return true;
  }

  bool Send(base::DictValue message) {
    std::string serialized;
    return base::JSONWriter::Write(message, &serialized) &&
           base::WriteFileDescriptor(stdin_.get(), serialized + "\n");
  }

  std::optional<base::DictValue> ReadResponse() {
    while (true) {
      const size_t newline = received_.find('\n');
      if (newline != std::string::npos) {
        std::string line = received_.substr(0, newline);
        received_.erase(0, newline + 1);
        std::optional<base::Value> parsed =
            base::JSONReader::Read(line, base::JSON_PARSE_RFC);
        if (!parsed || !parsed->is_dict()) {
          return std::nullopt;
        }
        return std::move(*parsed).TakeDict();
      }

      pollfd descriptor = {.fd = stdout_.get(), .events = POLLIN, .revents = 0};
      int poll_result;
      do {
        poll_result = poll(&descriptor, 1, 5000);
      } while (poll_result < 0 && errno == EINTR);
      if (poll_result <= 0 ||
          !(descriptor.revents & (POLLIN | POLLHUP | POLLERR))) {
        return std::nullopt;
      }
      std::array<char, 4096> buffer;
      const ssize_t bytes =
          HANDLE_EINTR(read(stdout_.get(), buffer.data(), buffer.size()));
      if (bytes <= 0) {
        return std::nullopt;
      }
      received_.append(buffer.data(), static_cast<size_t>(bytes));
    }
  }

  void CloseInput() { stdin_.reset(); }

  bool WaitForExit() {
    base::ScopedAllowBaseSyncPrimitivesForTesting allow_sync;
    int exit_code = -1;
    const bool exited =
        process_.WaitForExitWithTimeout(base::Seconds(5), &exit_code);
    if (exited) {
      process_.Close();
    }
    return exited && exit_code == 0;
  }

 private:
  base::Process process_;
  base::ScopedFD stdin_;
  base::ScopedFD stdout_;
  base::ScopedFD stderr_;
  std::string received_;
};

class PackagedHelperProcess {
 public:
  PackagedHelperProcess()
      : helper_(base::ThreadPool::CreateSequencedTaskRunner(
            {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
             base::TaskShutdownBehavior::BLOCK_SHUTDOWN})) {}

  ~PackagedHelperProcess() { helper_.Reset(); }

  bool Start(base::FilePath helper_path, base::FilePath user_data_dir) {
    base::test::TestFuture<bool> started;
    helper_.AsyncCall(&BlockingPackagedHelper::Start)
        .WithArgs(std::move(helper_path), std::move(user_data_dir))
        .Then(started.GetCallback());
    return started.Get();
  }

  bool Send(base::DictValue message) {
    base::test::TestFuture<bool> sent;
    helper_.AsyncCall(&BlockingPackagedHelper::Send)
        .WithArgs(std::move(message))
        .Then(sent.GetCallback());
    return sent.Get();
  }

  std::optional<base::DictValue> ReadResponse() {
    base::test::TestFuture<std::optional<base::DictValue>> response;
    helper_.AsyncCall(&BlockingPackagedHelper::ReadResponse)
        .Then(response.GetCallback());
    return response.Take();
  }

  void CloseInput() {
    base::test::TestFuture<void> closed;
    helper_.AsyncCall(&BlockingPackagedHelper::CloseInput)
        .Then(closed.GetCallback());
    EXPECT_TRUE(closed.Wait());
  }

  bool WaitForExit() {
    base::test::TestFuture<bool> exited;
    helper_.AsyncCall(&BlockingPackagedHelper::WaitForExit)
        .Then(exited.GetCallback());
    return exited.Get();
  }

 private:
  base::SequenceBound<BlockingPackagedHelper> helper_;
};

class FakeApprovalDelegate : public DaoMcpApprovalDelegate {
 public:
  struct Request {
    std::string connection_id;
    base::OnceCallback<void(bool)> callback;
  };

  void RequestApproval(const DaoMcpApprovalRequest& request,
                       BrowserWindowInterface* browser,
                       std::string_view connection_id,
                       base::OnceCallback<void(bool)> callback) override {
    request_ = request;
    browser_ = browser;
    requests_.push_back({.connection_id = std::string(connection_id),
                         .callback = std::move(callback)});
  }

  void RequestTabAccess(
      const DaoMcpApprovalRequest& request,
      BrowserWindowInterface* browser,
      std::string_view approval_id,
      base::OnceCallback<void(std::optional<std::string>)> callback) override {
    request_ = request;
    browser_ = browser;
    page_callbacks_.push_back(std::move(callback));
  }

  size_t page_request_count() const { return page_callbacks_.size(); }

  void ResolvePageAt(size_t index, std::optional<std::string> tab_id) {
    ASSERT_LT(index, page_callbacks_.size());
    ASSERT_TRUE(page_callbacks_[index]);
    std::move(page_callbacks_[index]).Run(std::move(tab_id));
  }

  void CancelApproval(std::string_view connection_id) override {
    cancelled_connection_ids_.push_back(std::string(connection_id));
  }

  bool has_pending_request() const {
    return std::ranges::any_of(requests_, [](const Request& request) {
      return !request.callback.is_null();
    });
  }
  size_t request_count() const { return requests_.size(); }
  const DaoMcpApprovalRequest& request() const { return request_; }
  BrowserWindowInterface* browser() const { return browser_; }
  const std::vector<std::string>& cancelled_connection_ids() const {
    return cancelled_connection_ids_;
  }

  void Resolve(bool allowed) {
    ASSERT_FALSE(requests_.empty());
    ResolveAt(requests_.size() - 1, allowed);
  }

  void ResolveAt(size_t index, bool allowed) {
    ASSERT_LT(index, requests_.size());
    ASSERT_TRUE(requests_[index].callback);
    std::move(requests_[index].callback).Run(allowed);
  }

 private:
  DaoMcpApprovalRequest request_;
  raw_ptr<BrowserWindowInterface> browser_ = nullptr;
  std::vector<Request> requests_;
  std::vector<base::OnceCallback<void(std::optional<std::string>)>>
      page_callbacks_;
  std::vector<std::string> cancelled_connection_ids_;
};

class AllowDuringCancelApprovalDelegate : public DaoMcpApprovalDelegate {
 public:
  bool has_pending_request() const { return !callback_.is_null(); }
  size_t request_count() const { return request_count_; }
  size_t cancelled_request_count() const { return cancelled_request_count_; }

  void RequestApproval(const DaoMcpApprovalRequest&,
                       BrowserWindowInterface*,
                       std::string_view,
                       base::OnceCallback<void(bool)> callback) override {
    ++request_count_;
    callback_ = std::move(callback);
  }

  void CancelApproval(std::string_view) override {
    if (callback_) {
      ++cancelled_request_count_;
      std::move(callback_).Run(true);
    }
  }

 private:
  size_t request_count_ = 0;
  size_t cancelled_request_count_ = 0;
  base::OnceCallback<void(bool)> callback_;
};

std::string ExactMaximumToolsListLine(std::string_view request_id) {
  const std::string prefix = R"({"version":1,"id":")" +
                             std::string(request_id) +
                             R"(","method":"tools/list","params":{"padding":")";
  const std::string suffix = R"("}})";
  CHECK_LT(prefix.size() + suffix.size(), kDaoMcpMaxLineBytes);
  std::string line = prefix;
  line.append(kDaoMcpMaxLineBytes - prefix.size() - suffix.size(), 'a');
  line.append(suffix);
  line.push_back('\n');
  return line;
}

class DaoMcpServiceBrowserTest : public InProcessBrowserTest {
 public:
  void SetUpOnMainThread() override {
    InProcessBrowserTest::SetUpOnMainThread();
    service_ = DaoMcpService::Get();
    service_->SetApprovalDelegate(nullptr);
    ASSERT_EQ(DaoMcpStatus::kDisabled, service_->GetStatus().state);
    ASSERT_TRUE(embedded_test_server()->Start());
    ASSERT_TRUE(ui_test_utils::NavigateToURL(
        browser(), embedded_test_server()->GetURL("/title1.html")));
  }

  void TearDownOnMainThread() override {
    service_->SetDevToolsCommandCallbackForTesting({});
    service_->SetApprovalDelegate(nullptr);
    service_->SetSpaceApprovalClockForTesting(nullptr);
    service_->SetEnabled(false);
    service_->SetPageYoloModeEnabled(false);
    service_->SetSpaceYoloModeEnabled(false);
    service_->SetTimeoutsForTesting(base::Seconds(5), base::Seconds(30));
    InProcessBrowserTest::TearDownOnMainThread();
  }

 protected:
  base::DictValue ReadMetadata() {
    base::ScopedAllowBlockingForTesting allow_blocking;
    base::FilePath user_data_dir =
        base::PathService::CheckedGet(chrome::DIR_USER_DATA);
    auto layout = base::MakeRefCounted<DaoMcpRuntimeFiles>(
        user_data_dir, base::GetCurrentProcId());
    std::string contents;
    EXPECT_TRUE(base::ReadFileToString(layout->metadata_path(), &contents));
    std::optional<base::Value> parsed =
        base::JSONReader::Read(contents, base::JSON_PARSE_RFC);
    EXPECT_TRUE(parsed);
    EXPECT_TRUE(parsed && parsed->is_dict());
    return parsed && parsed->is_dict() ? std::move(*parsed).TakeDict()
                                       : base::DictValue();
  }

  std::unique_ptr<TestMcpClient> ConnectClient() {
    base::DictValue metadata = ReadMetadata();
    const std::string* socket_path = metadata.FindString("socket_path");
    EXPECT_TRUE(socket_path);
    if (!socket_path) {
      return nullptr;
    }
    auto client = std::make_unique<TestMcpClient>(*socket_path);
    EXPECT_TRUE(client->Connect());
    return client;
  }

  void EnableService() {
    service_->SetEnabled(true);
    ASSERT_TRUE(base::test::RunUntil([this] {
      return service_->GetStatus().state == DaoMcpStatus::kListening;
    }));
  }

  bool RuntimeEndpointIsAbsent(
      const scoped_refptr<DaoMcpRuntimeFiles>& layout) {
    base::ScopedAllowBlockingForTesting allow_blocking;
    return !base::PathExists(layout->socket_path()) &&
           !base::PathExists(layout->metadata_path());
  }

  void WaitUntilListeningWithoutClient() {
    ASSERT_TRUE(base::test::RunUntil([this] {
      const DaoMcpServiceStatus status = service_->GetStatus();
      return status.state == DaoMcpStatus::kListening && !status.client;
    }));
  }

  base::DictValue ToolCall(std::string id,
                           std::string name = "get_page_info",
                           base::DictValue arguments = {}) {
    if (!arguments.contains("reason")) {
      arguments.Set("reason", "Inspect the page for the requested task.");
    }
    return base::DictValue()
        .Set("version", kDaoMcpIpcVersion)
        .Set("id", std::move(id))
        .Set("method", "tools/call")
        .Set("params", base::DictValue()
                           .Set("name", std::move(name))
                           .Set("arguments", std::move(arguments)));
  }

  base::DictValue PageApprovalCall(
      std::string id,
      BrowserWindowInterface* target_browser = nullptr) {
    auto* target = target_browser ? target_browser : browser();
    return ToolCall(
        std::move(id), "get_page_info",
        base::DictValue().Set(
            "tab_id", GetOrCreateSidebarTabId(
                          target->GetActiveTabInterface()->GetContents())));
  }

  base::DictValue CancelRequest(std::string request_id,
                                std::optional<std::string> id = std::nullopt) {
    base::DictValue request =
        base::DictValue()
            .Set("version", kDaoMcpIpcVersion)
            .Set("method", "tools/cancel")
            .Set("params",
                 base::DictValue().Set("request_id", std::move(request_id)));
    if (id) {
      request.Set("id", std::move(*id));
    }
    return request;
  }

  void ApproveFirstToolCall(TestMcpClient* client,
                            FakeApprovalDelegate* approval,
                            std::string request_id = "authorize-control") {
    const size_t expected = approval->request_count() + 1;
    ASSERT_TRUE(client->Send(ToolCall(
        std::move(request_id), "get_page_info",
        base::DictValue().Set(
            "tab_id",
            GetOrCreateSidebarTabId(
                browser()->tab_strip_model()->GetActiveWebContents())))));
    ASSERT_NO_FATAL_FAILURE(WaitForApprovalRequestCount(approval, expected));
    approval->Resolve(true);
    std::optional<base::DictValue> response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_TRUE(response->FindDict("result"));
    ASSERT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
  }

  void ApproveWindow(TestMcpClient* client, FakeApprovalDelegate* approval) {
    const size_t expected = approval->request_count() + 1;
    ASSERT_TRUE(client->Send(ToolCall("authorize-window", "list_tabs")));
    ASSERT_NO_FATAL_FAILURE(WaitForApprovalRequestCount(approval, expected));
    approval->Resolve(true);
    auto response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_EQ(0, response->FindIntByDottedPath("result.data.count"));
  }

  void ApprovePage(TestMcpClient* client,
                   FakeApprovalDelegate* approval,
                   content::WebContents* target) {
    const size_t expected = approval->page_request_count() + 1;
    ASSERT_TRUE(client->Send(ToolCall(
        "approve-page", "request_tab_access",
        base::DictValue().Set("tab_id", GetOrCreateSidebarTabId(target)))));
    ASSERT_TRUE(base::test::RunUntil([approval, expected] {
      return approval->page_request_count() == expected;
    }));
    approval->ResolvePageAt(expected - 1, GetOrCreateSidebarTabId(target));
    auto response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  }

  void WaitForApprovalRequestCount(FakeApprovalDelegate* approval,
                                   size_t expected_count) {
    ASSERT_TRUE(base::test::RunUntil([approval, expected_count] {
      return approval->request_count() == expected_count &&
             approval->has_pending_request();
    }));
  }

  base::DictValue ToolsListRequest(std::string id) {
    return base::DictValue()
        .Set("version", kDaoMcpIpcVersion)
        .Set("id", std::move(id))
        .Set("method", "tools/list")
        .Set("params", base::DictValue());
  }

  base::DictValue HelloRequest(const std::string& nonce,
                               std::string id = "hello-1") {
    return base::DictValue()
        .Set("version", kDaoMcpIpcVersion)
        .Set("id", std::move(id))
        .Set("method", "hello")
        .Set("params", base::DictValue()
                           .Set("nonce", nonce)
                           .Set("client", base::DictValue()
                                              .Set("name", "Test MCP Client")
                                              .Set("version", "1.0")));
  }

  base::DictValue InitializeRequest(std::string id) {
    return base::DictValue()
        .Set("jsonrpc", "2.0")
        .Set("id", std::move(id))
        .Set("method", "initialize")
        .Set("params",
             base::DictValue()
                 .Set("protocolVersion", "2025-11-25")
                 .Set("capabilities", base::DictValue())
                 .Set("clientInfo", base::DictValue()
                                        .Set("name", "Packaged Helper E2E")
                                        .Set("version", "1.0")));
  }

  base::DictValue InitializedNotification() {
    return base::DictValue()
        .Set("jsonrpc", "2.0")
        .Set("method", "notifications/initialized")
        .Set("params", base::DictValue());
  }

  std::string nonce() {
    base::DictValue metadata = ReadMetadata();
    const std::string* value = metadata.FindString("nonce");
    EXPECT_TRUE(value);
    return value ? *value : std::string();
  }

  raw_ptr<DaoMcpService> service_ = nullptr;
};

class DaoMcpControlBannerTest : public DaoMcpServiceBrowserTest {};

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest, IsDisabledByDefault) {
  EXPECT_FALSE(g_browser_process->local_state()->GetBoolean(
      prefs::kDaoMcpServerEnabled));
  EXPECT_EQ(DaoMcpStatus::kDisabled, service_->GetStatus().state);

  base::FilePath user_data_dir =
      base::PathService::CheckedGet(chrome::DIR_USER_DATA);
  auto layout = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      user_data_dir, base::GetCurrentProcId());
  EXPECT_TRUE(base::test::RunUntil(
      [this, layout] { return RuntimeEndpointIsAbsent(layout); }));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       YoloModeApprovesPagesAndRestoresPromptsWhenDisabled) {
  EXPECT_FALSE(service_->IsPageYoloModeEnabled());
  EXPECT_FALSE(service_->IsSpaceYoloModeEnabled());
  service_->SetPageYoloModeEnabled(true);
  EXPECT_TRUE(g_browser_process->local_state()->GetBoolean(
      prefs::kDaoMcpPageYoloModeEnabled));
  EXPECT_EQ(DaoMcpStatus::kDisabled, service_->GetStatus().state);
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(PageApprovalCall("initial-page")));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(true, response->FindBoolByDottedPath("result.ok"));
  EXPECT_EQ(1u, service_->GetControlledTargetCount());
  EXPECT_EQ(0u, approval.request_count());

  // Page auto-approval never authorizes Dao Lite.
  ASSERT_TRUE(client->Send(ToolCall("separate-space-consent", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 1);
  EXPECT_TRUE(approval.request().background_space);
  approval.Resolve(false);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindDict("error"));

  auto* first = browser()->tab_strip_model()->GetActiveWebContents();
  const std::string first_id = GetOrCreateSidebarTabId(first);
  ASSERT_TRUE(AddTabAtIndex(1, embedded_test_server()->GetURL("/title2.html"),
                            ui::PAGE_TRANSITION_TYPED));
  auto* second = browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_NE(first, second);
  const std::string second_id = GetOrCreateSidebarTabId(second);
  ASSERT_TRUE(client->Send(ToolCall("current-page", "request_tab_access")));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_EQ(second_id, *response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_EQ(0u, approval.page_request_count());

  const std::string connection_id =
      service_->GetConnections().front().connection_id;
  service_->RevokeTab(connection_id, first_id);
  EXPECT_FALSE(service_->IsTargetControlled(first));
  ASSERT_TRUE(
      client->Send(ToolCall("explicit-page", "request_tab_access",
                            base::DictValue().Set("tab_id", first_id))));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_EQ(first_id, *response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_EQ(0u, approval.page_request_count());

  service_->SetPageYoloModeEnabled(false);
  service_->RevokeTab(connection_id, first_id);
  ApprovePage(client.get(), &approval, first);
  EXPECT_EQ(1u, approval.page_request_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       YoloModeApprovesWindowWithoutGrantingEveryPage) {
  service_->SetPageYoloModeEnabled(true);
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall("window", "list_tabs")));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(0, response->FindIntByDottedPath("result.data.count"));
  EXPECT_EQ(0u, approval.request_count());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());

  // An ineligible active page must not silently select another open page.
  ASSERT_TRUE(
      AddTabAtIndex(1, GURL("dao://settings"), ui::PAGE_TRANSITION_TYPED));
  ASSERT_TRUE(client->Send(ToolCall("internal-page", "request_tab_access")));
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_FALSE(response->FindBoolByDottedPath("result.ok").value_or(false));
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  EXPECT_EQ(0u, approval.page_request_count());

  auto other = ConnectClient();
  ASSERT_TRUE(other->Send(HelloRequest(nonce())));
  ASSERT_TRUE(other->Read());
  ASSERT_TRUE(other->Send(PageApprovalCall("explicit-internal-page")));
  response = other->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindDict("error"));
  EXPECT_EQ(0u, approval.request_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       YoloModeApprovesSpacesWithoutRememberingConsent) {
  service_->SetSpaceYoloModeEnabled(true);
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall(
      "create", "create_space", base::DictValue().Set("name", "YOLO task"))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  const std::string* id =
      response->FindStringByDottedPath("result.data.space_id");
  ASSERT_TRUE(id) << response->DebugString();
  const std::string space_id = *id;
  EXPECT_EQ(0u, approval.request_count());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  EXPECT_TRUE(g_browser_process->local_state()
                  ->GetList(prefs::kDaoAgentSpaceAllowedClients)
                  .empty());
  ASSERT_TRUE(client->Send(ToolCall(
      "info", "get_page_info", base::DictValue().Set("space_id", space_id))));
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(true, response->FindBoolByDottedPath("result.ok"));

  // Dao Lite auto-approval never authorizes existing browser pages.
  ASSERT_TRUE(client->Send(PageApprovalCall("separate-page-consent")));
  WaitForApprovalRequestCount(&approval, 1);
  EXPECT_FALSE(approval.request().background_space);
  approval.Resolve(true);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(true, response->FindBoolByDottedPath("result.ok"));

  service_->SetSpaceYoloModeEnabled(false);
  ASSERT_TRUE(
      client->Send(ToolCall("after-disable", "get_page_info",
                            base::DictValue().Set("space_id", space_id))));
  WaitForApprovalRequestCount(&approval, 2);
  EXPECT_TRUE(approval.request().background_space);
  approval.Resolve(false);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindDict("error"));
  DaoAgentSpaceService::GetForProfile(browser()->GetProfile())->Stop(space_id);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       YoloModeKeepsSiteSkillsConsentSeparate) {
  service_->SetPageYoloModeEnabled(true);
  service_->SetSpaceYoloModeEnabled(true);
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(
      ToolCall("skills", "get_site_skills",
               base::DictValue().Set("url", "https://example.com"))));
  WaitForApprovalRequestCount(&approval, 1);
  EXPECT_EQ(std::optional<std::string>("example.com"),
            approval.request().site_skills_host);
  approval.Resolve(false);
  auto response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("result.error.code"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       YoloModeEnableResolvesPendingInitialApproval) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  for (bool explicit_page : {false, true}) {
    SCOPED_TRACE(explicit_page);
    service_->SetPageYoloModeEnabled(false);
    auto client = ConnectClient();
    ASSERT_TRUE(client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(client->Read());
    const size_t index = approval.request_count();
    ASSERT_TRUE(client->Send(explicit_page ? PageApprovalCall("pending")
                                           : ToolCall("pending", "list_tabs")));
    WaitForApprovalRequestCount(&approval, index + 1);
    service_->SetSpaceYoloModeEnabled(true);
    EXPECT_EQ(DaoMcpStatus::kPendingApproval, service_->GetStatus().state);
    service_->SetPageYoloModeEnabled(true);
    ASSERT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
    auto response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_EQ(true, response->FindBoolByDottedPath("result.ok"));
    EXPECT_EQ(explicit_page ? 1u : 0u, service_->GetControlledTargetCount());
    EXPECT_FALSE(approval.cancelled_connection_ids().empty());
    approval.ResolveAt(index, false);
    EXPECT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
    service_->StopControl(service_->GetConnections().front().connection_id);
    WaitUntilListeningWithoutClient();
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       YoloModeEnableResolvesPendingTabAccess) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  const std::string connection_id =
      service_->GetConnections().front().connection_id;
  auto* first = browser()->tab_strip_model()->GetActiveWebContents();
  const std::string first_id = GetOrCreateSidebarTabId(first);
  ASSERT_TRUE(AddTabAtIndex(1, embedded_test_server()->GetURL("/title2.html"),
                            ui::PAGE_TRANSITION_TYPED));
  auto* second = browser()->tab_strip_model()->GetActiveWebContents();
  const std::string second_id = GetOrCreateSidebarTabId(second);
  for (bool explicit_page : {true, false}) {
    SCOPED_TRACE(explicit_page);
    service_->SetPageYoloModeEnabled(false);
    const size_t index = approval.page_request_count();
    ASSERT_TRUE(client->Send(
        ToolCall("pending-page", "request_tab_access",
                 explicit_page ? base::DictValue().Set("tab_id", first_id)
                               : base::DictValue())));
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return approval.page_request_count() == index + 1; }));
    service_->SetPageYoloModeEnabled(true);
    ASSERT_TRUE(service_->IsTargetControlled(explicit_page ? first : second));
    auto response = client->Read();
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->FindStringByDottedPath("result.data.tab_id"));
    EXPECT_EQ(explicit_page ? first_id : second_id,
              *response->FindStringByDottedPath("result.data.tab_id"));
    EXPECT_FALSE(service_->IsTargetControlled(explicit_page ? second : first));
    service_->RevokeTab(connection_id, explicit_page ? first_id : second_id);
  }

  service_->SetPageYoloModeEnabled(false);
  ASSERT_TRUE(
      client->Send(ToolCall("new-page-request", "request_tab_access",
                            base::DictValue().Set("tab_id", first_id))));
  ASSERT_TRUE(
      base::test::RunUntil([&] { return approval.page_request_count() == 3; }));
  approval.ResolvePageAt(0, first_id);
  approval.ResolvePageAt(1, first_id);
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  approval.ResolvePageAt(2, std::nullopt);
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(false, response->FindBoolByDottedPath("result.ok"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       YoloModeEnableRejectsIneligiblePendingPickerTarget) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  ASSERT_TRUE(
      AddTabAtIndex(1, GURL("dao://settings"), ui::PAGE_TRANSITION_TYPED));
  ASSERT_TRUE(client->Send(ToolCall("picker", "request_tab_access")));
  ASSERT_TRUE(
      base::test::RunUntil([&] { return approval.page_request_count() == 1; }));
  const size_t completed = service_->tool_call_completion_count_for_testing();
  service_->SetPageYoloModeEnabled(true);
  ASSERT_GT(service_->tool_call_completion_count_for_testing(), completed);
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(false, response->FindBoolByDottedPath("result.ok"));
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       YoloModeEnableResolvesPendingSpacesWithoutConsentGrant) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto first = ConnectClient();
  auto second = ConnectClient();
  for (auto* client : {first.get(), second.get()}) {
    ASSERT_TRUE(client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(client->Read());
    ASSERT_TRUE(client->Send(ToolCall("pending-space", "list_spaces")));
  }
  WaitForApprovalRequestCount(&approval, 2);
  const size_t completed = service_->tool_call_completion_count_for_testing();
  service_->SetPageYoloModeEnabled(true);
  EXPECT_EQ(completed, service_->tool_call_completion_count_for_testing());
  service_->SetSpaceYoloModeEnabled(true);
  ASSERT_EQ(completed + 2, service_->tool_call_completion_count_for_testing());
  for (auto* client : {first.get(), second.get()}) {
    auto response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_EQ(true, response->FindBoolByDottedPath("result.ok"));
  }
  EXPECT_EQ(2u, approval.cancelled_connection_ids().size());
  EXPECT_TRUE(g_browser_process->local_state()
                  ->GetList(prefs::kDaoAgentSpaceAllowedClients)
                  .empty());
  service_->SetSpaceYoloModeEnabled(false);
  ASSERT_TRUE(first->Send(ToolCall("renew", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 3);
  // An old dialog must not authorize this newer request after YOLO is off.
  approval.ResolveAt(0, true);
  approval.ResolveAt(1, true);
  EXPECT_EQ(completed + 2, service_->tool_call_completion_count_for_testing());
  approval.ResolveAt(2, false);
  auto response = first->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindDict("error"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       YoloModeDisableRechecksScriptSubcalls) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto* spaces = DaoAgentSpaceService::GetForProfile(browser()->GetProfile());
  for (bool manual_consent : {false, true}) {
    SCOPED_TRACE(manual_consent);
    service_->SetSpaceYoloModeEnabled(!manual_consent);
    auto client = ConnectClient();
    ASSERT_TRUE(client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(client->Read());
    ASSERT_TRUE(client->Send(ToolCall(
        "create", "create_space",
        base::DictValue()
            .Set("name", "Script gate")
            .Set("url",
                 embedded_test_server()->GetURL("/title1.html").spec()))));
    if (manual_consent) {
      WaitForApprovalRequestCount(&approval, 1);
      approval.Resolve(true);
    }
    auto response = client->Read();
    ASSERT_TRUE(response);
    const std::string* id =
        response->FindStringByDottedPath("result.data.space_id");
    ASSERT_TRUE(id);
    auto* contents = spaces->FindSpace(*id)->GetCurrentContents();
    ASSERT_TRUE(content::WaitForLoadStop(contents));
    service_->SetSpaceYoloModeEnabled(true);
    ASSERT_TRUE(client->Send(
        ToolCall("script", "run_browser_script",
                 base::DictValue().Set("space_id", *id).Set("code", R"JS(
          await space.eval("document.title = 'YOLO waiting'");
          try {
            await space.call('wait_for_element', {
              role: 'button', text: 'Resume', timeout_ms: 5000,
            });
            await dao.createSpace('After switch');
            return 'allowed';
          } catch (error) {
            return error.code;
          }
        )JS"))));
    ASSERT_TRUE(base::test::RunUntil(
        [&] { return contents->GetTitle() == u"YOLO waiting"; }));
    service_->SetSpaceYoloModeEnabled(false);
    ASSERT_TRUE(content::ExecJs(
        contents, "document.body.innerHTML = '<button>Resume</button>'"));
    response = client->Read();
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->FindStringByDottedPath("result.data.result"))
        << response->DebugString();
    EXPECT_EQ(manual_consent ? "allowed" : "AUTHORIZATION_DENIED",
              *response->FindStringByDottedPath("result.data.result"));
    EXPECT_EQ(manual_consent ? 2u : 1u, spaces->GetActiveSpaceCount());
    DaoAgentSpaceService::StopSpacesForClient(DaoToolClient::kMcp);
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SpaceCallsUseBackgroundApprovalWithoutTabLease) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());

  ASSERT_TRUE(client->Send(ToolCall(
      "create-space", "create_space",
      base::DictValue()
          .Set("name", "Background task")
          .Set("reason", "Work in the background for the user."))));
  WaitForApprovalRequestCount(&approval, 1);
  EXPECT_TRUE(approval.request().background_space);
  approval.Resolve(true);

  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  const base::DictValue* data =
      response->FindDictByDottedPath("result.data");
  ASSERT_TRUE(data) << response->DebugString();
  const std::string* space_id = data->FindString("space_id");
  ASSERT_TRUE(space_id);
  EXPECT_EQ(0u, service_->GetControlledTargetCount());

  // Later space calls on the same connection need no further approval.
  ASSERT_TRUE(client->Send(ToolCall(
      "page-info", "get_page_info",
      base::DictValue().Set("space_id", *space_id))));
  std::optional<base::DictValue> info = client->Read();
  ASSERT_TRUE(info);
  EXPECT_TRUE(info->FindBoolByDottedPath("result.ok").value_or(false))
      << info->DebugString();
  EXPECT_EQ(1u, approval.request_count());

  auto* spaces = DaoAgentSpaceService::GetForProfile(browser()->GetProfile());
  auto* space = spaces->FindSpace(*space_id);
  ASSERT_TRUE(space);
  constexpr char kHelpReason[] = "Choose the delivery address.";
  ASSERT_TRUE(client->Send(ToolCall(
      "help", "request_user_help",
      base::DictValue().Set("space_id", *space_id).Set("reason", kHelpReason))));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return space->handoff_message() == kHelpReason; }));
  ASSERT_TRUE(spaces->HandBack(*space_id));
  auto handoff = client->Read();
  ASSERT_TRUE(handoff);
  EXPECT_TRUE(handoff->FindDictByDottedPath("result.data.user_changes"));
  EXPECT_EQ(1u, approval.request_count());
  spaces->Stop(*space_id);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SiteSkillsConsentIsScopedToOneReadAndProfile) {
  auto* skills =
      DaoAgentSkillServiceFactory::GetForProfile(browser()->GetProfile());
  ASSERT_TRUE(skills);
  for (const auto& [id, host] :
       std::vector<std::pair<std::string, std::string>>{
           {"matching", "example.com"}, {"other", "other.test"},
           {"global", ""}, {"disabled", "example.com"}}) {
    base::test::TestFuture<bool> saved;
    skills->SaveUserSkill(
        id, "---\nname: " + id + "\ndescription: Site instructions\nhosts:\n  - \"" +
                (host.empty() ? "*" : host) +
                "\"\n---\nSave the draft before publishing.\n",
        host, saved.GetCallback());
    ASSERT_TRUE(saved.Get());
  }
  base::test::TestFuture<bool> disabled;
  skills->SetSkillDisabled("disabled", true, disabled.GetCallback());
  ASSERT_TRUE(disabled.Get());

  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall(
      "skills", "get_site_skills",
      base::DictValue().Set("url", "https://author.example.com/chapters"))));
  WaitForApprovalRequestCount(&approval, 1);
  EXPECT_FALSE(approval.request().background_space);
  EXPECT_EQ(std::optional<std::string>("author.example.com"),
            approval.request().site_skills_host);
  EXPECT_FALSE(approval.request().tab_target);
  EXPECT_TRUE(approval.request().tab_choices.empty());
  EXPECT_EQ(browser(), approval.browser());

  // Switching the active profile cannot change which notes were approved.
  ProfileManager* manager = g_browser_process->profile_manager();
  Profile& secondary = profiles::testing::CreateProfileSync(
      manager, manager->GenerateNextProfileDirectoryPath());
  auto* secondary_browser = CreateBrowser(&secondary);
  secondary_browser->GetWindow()->Show();
  ui_test_utils::WaitForBrowserSetLastActive(secondary_browser);
  approval.Resolve(true);
  auto response = client->Read();
  ASSERT_TRUE(response);
  const base::ListValue* entries =
      response->FindListByDottedPath("result.data.skills");
  ASSERT_TRUE(entries);
  ASSERT_EQ(1u, entries->size());
  const base::DictValue& entry = entries->front().GetDict();
  ASSERT_TRUE(entry.FindString("name"));
  ASSERT_TRUE(entry.FindString("instructions"));
  EXPECT_EQ("matching", *entry.FindString("name"));
  EXPECT_NE(std::string::npos, entry.FindString("instructions")->find(
                                 "Save the draft before publishing."));
  EXPECT_TRUE(service_->GetConnections().empty());

  ASSERT_TRUE(client->Send(ToolCall(
      "read-again", "get_site_skills",
      base::DictValue().Set("url", "https://author.example.com/chapters"))));
  WaitForApprovalRequestCount(&approval, 2);
  approval.Resolve(false);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("result.error.code"));

  // Reading notes neither grants Lite access nor window access.
  ASSERT_TRUE(client->Send(ToolCall("spaces", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 3);
  EXPECT_TRUE(approval.request().background_space);
  approval.Resolve(true);
  ASSERT_TRUE(client->Read());
  // Conversely, an existing Lite grant does not replace read consent.
  ASSERT_TRUE(client->Send(ToolCall(
      "after-lite", "get_site_skills",
      base::DictValue().Set("url", "https://example.com/"))));
  WaitForApprovalRequestCount(&approval, 4);
  EXPECT_FALSE(approval.request().background_space);
  approval.Resolve(false);
  ASSERT_TRUE(client->Read());
  ASSERT_NO_FATAL_FAILURE(ApproveWindow(client.get(), &approval));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SiteSkillsRejectInvalidRequestsBeforeConsent) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  for (const auto& url : {"file:///private/notes", "not a URL"}) {
    ASSERT_TRUE(client->Send(ToolCall(
        "invalid", "get_site_skills", base::DictValue().Set("url", url))));
    auto response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_EQ("INVALID_ARGUMENT",
              *response->FindStringByDottedPath("error.code"));
  }
  ASSERT_TRUE(client->Send(ToolCall(
      "no-reason", "get_site_skills",
      base::DictValue().Set("url", "https://example.com").Set("reason", ""))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindDict("error"));
  EXPECT_EQ(0u, approval.request_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SiteSkillsCancelCannotApproveReusedRequestId) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall(
      "skills", "get_site_skills",
      base::DictValue().Set("url", "https://example.com"))));
  WaitForApprovalRequestCount(&approval, 1);
  ASSERT_TRUE(client->Send(CancelRequest("skills")));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("TOOL_CANCELLED",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ(1u, approval.cancelled_connection_ids().size());

  ASSERT_TRUE(client->Send(ToolCall(
      "skills", "get_site_skills",
      base::DictValue().Set("url", "https://other.test"))));
  WaitForApprovalRequestCount(&approval, 2);
  approval.ResolveAt(0, true);
  approval.ResolveAt(1, false);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("result.error.code"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SiteSkillsTimeoutCannotReenterAsAllowed) {
  AllowDuringCancelApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  service_->SetTimeoutsForTesting(base::Seconds(5), base::Milliseconds(100));
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall(
      "timeout", "get_site_skills",
      base::DictValue().Set("url", "https://example.com"))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("AUTHORIZATION_TIMEOUT",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ(1u, approval.cancelled_request_count());
  EXPECT_TRUE(service_->GetConnections().empty());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SiteSkillsDisconnectCancelsPendingConsent) {
  AllowDuringCancelApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall(
      "disconnect", "get_site_skills",
      base::DictValue().Set("url", "https://example.com"))));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return approval.has_pending_request(); }));
  client->Disconnect();
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return approval.cancelled_request_count() == 1; }));
  EXPECT_TRUE(service_->GetConnections().empty());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       UploadPathsRequireOneDecisionPerSelection) {
  base::ScopedAllowBlockingForTesting allow_blocking;
  base::ScopedTempDir dir;
  ASSERT_TRUE(dir.CreateUniqueTempDir());
  const auto path = dir.GetPath().AppendASCII("report.txt");
  ASSERT_TRUE(base::WriteFile(path, "generated report"));
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_NO_FATAL_FAILURE(ApproveFirstToolCall(client.get(), &approval));
  service_->SetPageYoloModeEnabled(true);
  auto* target = browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input type=file hidden id=attachment>';
    window.events = [];
    for (const type of ['input', 'change']) {
      document.addEventListener(type, e => events.push(type + ':' + e.isTrusted));
    }
  )"));
  ASSERT_TRUE(client->Send(ToolCall("query", "query_elements",
                                    base::DictValue().Set("role", "file"))));
  auto query = client->Read();
  ASSERT_TRUE(query);
  const auto* data = query->FindDictByDottedPath("result.data");
  ASSERT_TRUE(data) << query->DebugString();
  const auto* matches = data->FindList("matches");
  ASSERT_TRUE(matches && matches->size() == 1);
  auto args = base::DictValue()
                  .Set("document_id", *data->FindString("document_id"))
                  .Set("snapshot_id", *data->FindString("snapshot_id"))
                  .Set("ref_id", *(*matches)[0].GetDict().FindString("ref_id"))
                  .Set("paths", base::ListValue().Append(path.AsUTF8Unsafe()));
  auto start_upload = [&](size_t requests) {
    ASSERT_TRUE(client->Send(ToolCall("upload", "upload_files", args.Clone())));
    ASSERT_NO_FATAL_FAILURE(WaitForApprovalRequestCount(&approval, requests));
    ASSERT_TRUE(approval.request().file_upload);
    EXPECT_EQ(
        target->GetPrimaryMainFrame()->GetLastCommittedOrigin().Serialize(),
        approval.request().file_upload->origin);
    const auto& requested = *args.FindList("paths");
    const auto& displayed = approval.request().file_upload->paths;
    ASSERT_EQ(requested.size(), displayed.size());
    for (size_t i = 0; i < requested.size(); ++i) {
      EXPECT_EQ(requested[i].GetString(), displayed[i]);
    }
  };
  auto expect_error = [&](std::string_view code) {
    auto response = client->Read();
    ASSERT_TRUE(response);
    const auto* error = response->FindStringByDottedPath("result.error.code");
    ASSERT_TRUE(error) << response->DebugString();
    EXPECT_EQ(code, *error);
    EXPECT_EQ(0, content::EvalJs(target, "attachment.files.length"));
  };
  ASSERT_NO_FATAL_FAILURE(start_upload(2));
  approval.Resolve(false);
  ASSERT_NO_FATAL_FAILURE(expect_error("AUTHORIZATION_DENIED"));
  ASSERT_NO_FATAL_FAILURE(start_upload(3));
  ASSERT_TRUE(client->Send(CancelRequest("upload")));
  ASSERT_NO_FATAL_FAILURE(expect_error("TOOL_CANCELLED"));
  EXPECT_EQ(1u, approval.cancelled_connection_ids().size());

  ASSERT_NO_FATAL_FAILURE(start_upload(4));
  approval.ResolveAt(2, true);  // A cancelled prompt with the same request id.
  ASSERT_TRUE(content::ExecJs(
      target, "attachment.replaceWith(attachment.cloneNode())"));
  approval.Resolve(true);
  ASSERT_NO_FATAL_FAILURE(expect_error("INVALID_ARGUMENT"));
  EXPECT_EQ(0, content::EvalJs(target, "events.length"));

  const auto other = dir.GetPath().AppendASCII("other.txt");
  ASSERT_TRUE(base::WriteFile(other, "second report"));
  args.FindList("paths")->Append(other.AsUTF8Unsafe());
  ASSERT_TRUE(content::ExecJs(target, "attachment.multiple = true"));
  ASSERT_NO_FATAL_FAILURE(start_upload(5));
  // A page-defined property must not hide a change to the native control.
  ASSERT_TRUE(content::ExecJs(target, R"(
    attachment.removeAttribute('multiple');
    Object.defineProperty(attachment, 'multiple', {value: true, configurable: true});
  )"));
  approval.Resolve(true);
  ASSERT_NO_FATAL_FAILURE(expect_error("INVALID_ARGUMENT"));
  ASSERT_TRUE(content::ExecJs(target, "delete attachment.multiple"));

  args.Set("paths", base::ListValue().Append(path.AsUTF8Unsafe()));
  ASSERT_NO_FATAL_FAILURE(start_upload(6));
  ASSERT_TRUE(base::DeleteFile(path));
  ASSERT_TRUE(base::CreateSymbolicLink(other, path));
  approval.Resolve(true);
  ASSERT_NO_FATAL_FAILURE(expect_error("INVALID_ARGUMENT"));
  EXPECT_EQ(0, content::EvalJs(target, "events.length"));
  ASSERT_TRUE(base::DeleteFile(path));
  ASSERT_TRUE(base::WriteFile(path, "generated report"));

  ASSERT_NO_FATAL_FAILURE(start_upload(7));
  approval.Resolve(true);
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(
      response->FindBoolByDottedPath("result.data.selected").value_or(false))
      << response->DebugString();
  EXPECT_EQ(1, response->FindIntByDottedPath("result.data.count"));
  EXPECT_EQ("input:true,change:true",
            content::EvalJs(target, "events.join(',')"));
  EXPECT_EQ("report.txt", content::EvalJs(target, "attachment.files[0].name"));
  EXPECT_EQ("generated report",
            content::EvalJs(target, "attachment.files[0].text()"));

  ASSERT_NO_FATAL_FAILURE(start_upload(8));
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title2.html")));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindDictByDottedPath("result.error"))
      << response->DebugString();
  EXPECT_EQ(2u, approval.cancelled_connection_ids().size());
  approval.Resolve(true);
  EXPECT_EQ(0u, service_->page_operation_count_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       UploadFromLiteScriptPinsSpaceAndAsksInRegularWindow) {
  base::ScopedAllowBlockingForTesting allow_blocking;
  base::ScopedTempDir dir;
  ASSERT_TRUE(dir.CreateUniqueTempDir());
  const auto path = dir.GetPath().AppendASCII("attachment.pdf");
  ASSERT_TRUE(base::WriteFile(path, "test attachment"));
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  service_->SetSpaceYoloModeEnabled(true);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  const auto script =
      content::JsReplace(R"JS(
    const s = await dao.createSpace('Attach a file', $1, {logins: false});
    await s.eval("document.body.innerHTML = '<input type=file hidden>'");
    const field = (await s.find({role: 'file', require_count: 1})).matches[0];
    await s.upload(field, $2);
    const name = await s.eval("document.querySelector('input').files[0].name");
    await s.finish();
    return name;
  )JS",
                         embedded_test_server()->GetURL("/title1.html").spec(),
                         path.AsUTF8Unsafe());
  ASSERT_TRUE(client->Send(ToolCall("run", "run_browser_script",
                                    base::DictValue().Set("code", script))));
  ASSERT_NO_FATAL_FAILURE(WaitForApprovalRequestCount(&approval, 1));
  ASSERT_TRUE(approval.request().file_upload);
  EXPECT_EQ(browser(), approval.browser());
  EXPECT_EQ("Test MCP Client", approval.request().client.name);
  EXPECT_EQ(std::vector<std::string>{path.AsUTF8Unsafe()},
            approval.request().file_upload->paths);
  approval.Resolve(true);
  auto response = client->Read();
  ASSERT_TRUE(response);
  const auto* result = response->FindStringByDottedPath("result.data.result");
  ASSERT_TRUE(result) << response->DebugString();
  EXPECT_EQ("attachment.pdf", *result);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SaveSkillRequiresOneSaveConsentAndPinsProfile) {
  base::ScopedAllowBlockingForTesting allow_blocking;
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(
      client->Send(ToolCall("save", "save_skill", SaveSkillArguments())));
  WaitForApprovalRequestCount(&approval, 1);
  ASSERT_TRUE(approval.request().skill_save);
  EXPECT_EQ("publishing", approval.request().skill_save->skill_id);
  EXPECT_EQ("example.com", approval.request().skill_save->host);
  EXPECT_EQ(kSavedSkillMd, approval.request().skill_save->skill_md);
  EXPECT_FALSE(approval.request().background_space);
  EXPECT_FALSE(approval.request().site_skills_host);
  EXPECT_FALSE(approval.request().tab_target);
  EXPECT_TRUE(approval.request().tab_choices.empty());
  const auto site_path = SavedSkillPath(browser()->GetProfile(), "example.com");
  EXPECT_FALSE(base::PathExists(site_path));

  ProfileManager* manager = g_browser_process->profile_manager();
  Profile& secondary = profiles::testing::CreateProfileSync(
      manager, manager->GenerateNextProfileDirectoryPath());
  auto* secondary_browser = CreateBrowser(&secondary);
  secondary_browser->GetWindow()->Show();
  ui_test_utils::WaitForBrowserSetLastActive(secondary_browser);
  approval.Resolve(true);
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(
      response->FindBoolByDottedPath("result.data.saved").value_or(false))
      << response->DebugString();
  std::string contents;
  ASSERT_TRUE(base::ReadFileToString(site_path, &contents));
  EXPECT_EQ(kSavedSkillMd, contents);
  EXPECT_FALSE(base::PathExists(SavedSkillPath(&secondary, "example.com")));
  EXPECT_TRUE(service_->GetConnections().empty());

  browser()->GetWindow()->Show();
  ui_test_utils::WaitForBrowserSetLastActive(browser());
  ASSERT_TRUE(client->Send(ToolCall(
      "denied", "save_skill",
      SaveSkillArguments().Set("skill_md",
                               std::string(kSavedSkillMd) + "New step.\n"))));
  WaitForApprovalRequestCount(&approval, 2);
  approval.Resolve(false);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("result.error.code"));
  ASSERT_TRUE(base::ReadFileToString(site_path, &contents));
  EXPECT_EQ(kSavedSkillMd, contents);

  // Lite and page grants must not authorize writes to future instructions.
  ASSERT_TRUE(client->Send(ToolCall("lite", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 3);
  approval.Resolve(true);
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(
      ToolCall("global", "save_skill", SaveSkillArguments(""))));
  WaitForApprovalRequestCount(&approval, 4);
  ASSERT_TRUE(approval.request().skill_save);
  EXPECT_TRUE(approval.request().skill_save->host.empty());
  approval.Resolve(true);
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  const auto global_path = SavedSkillPath(browser()->GetProfile(), "");
  ASSERT_TRUE(base::ReadFileToString(global_path, &contents));
  EXPECT_EQ(kSavedSkillMd, contents);

  ASSERT_NO_FATAL_FAILURE(ApproveWindow(client.get(), &approval));
  const size_t previous_requests = approval.request_count();
  const std::string replacement =
      std::string(kSavedSkillMd) + "Check the result.\n";
  ASSERT_TRUE(client->Send(ToolCall(
      "overwrite", "save_skill",
      SaveSkillArguments("").Set("skill_md", replacement))));
  WaitForApprovalRequestCount(&approval, previous_requests + 1);
  approval.Resolve(true);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(
      response->FindBoolByDottedPath("result.data.saved").value_or(false));
  ASSERT_TRUE(base::ReadFileToString(global_path, &contents));
  EXPECT_EQ(replacement, contents);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SaveSkillRejectsInvalidRequestsBeforeConsent) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  const std::vector<std::pair<std::string, std::string>> invalid = {
      {"skill_id", "../escape"},
      {"skill_id", ""},
      {"skill_id", "/absolute"},
      {"skill_id", "a\\b"},
      {"skill_id", std::string(65, 'a')},
      {"host", "../other"},
      {"host", "https://example.com"},
      {"host", "*.example.com"},
      {"host", "Example.com"},
      {"host", "example.com:443"},
      {"host", "example..com"},
      {"host", "-example.com"},
      {"skill_md", "No frontmatter"},
      {"skill_md", "---\nname: Missing description\n---\nInstructions"},
      {"skill_md", "---\nname: Empty\ndescription: No body\n---\n"},
      {"skill_md", "---\nname: Broad\ndescription: Scope\n"
                   "hosts: [\"*\"]\n---\nDo it"},
      {"skill_md", "---\nname: Other\ndescription: Scope\nhosts:\n"
                   " - other.test\n---\nDo it"},
      {"skill_md", std::string(kSavedSkillMd) + std::string(65536, 'x')},
      {"skill_md", std::string(kSavedSkillMd) + '\0'},
      {"reason", ""},
      {"space_id", "space"},
      {"tab_id", "tab"}};
  for (const auto& [field, value] : invalid) {
    SCOPED_TRACE(field + ": " + value.substr(0, 80));
    ASSERT_TRUE(client->Send(ToolCall(
        "invalid", "save_skill", SaveSkillArguments().Set(field, value))));
    auto response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_TRUE(response->FindDict("error")) << response->DebugString();
  }
  EXPECT_EQ(0u, approval.request_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SaveSkillCancelCannotApproveReusedRequestId) {
  base::ScopedAllowBlockingForTesting allow_blocking;
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(
      client->Send(ToolCall("save", "save_skill", SaveSkillArguments())));
  WaitForApprovalRequestCount(&approval, 1);
  ASSERT_TRUE(client->Send(CancelRequest("save")));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("TOOL_CANCELLED",
            *response->FindStringByDottedPath("result.error.code"));
  ASSERT_TRUE(
      client->Send(ToolCall("save", "save_skill", SaveSkillArguments(""))));
  WaitForApprovalRequestCount(&approval, 2);
  approval.ResolveAt(0, true);
  approval.ResolveAt(1, false);
  ASSERT_TRUE(client->Read());
  // Drain the skill runner before checking that no late write was dispatched.
  base::test::TestFuture<std::vector<SkillRegistryEntry>> registry;
  DaoAgentSkillServiceFactory::GetForProfile(browser()->GetProfile())
      ->GetSkillRegistry(registry.GetCallback());
  ASSERT_TRUE(registry.Wait());
  EXPECT_FALSE(
      base::PathExists(SavedSkillPath(browser()->GetProfile(), "example.com")));
  EXPECT_FALSE(base::PathExists(SavedSkillPath(browser()->GetProfile(), "")));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SaveSkillTimeoutAndDisconnectCannotWrite) {
  base::ScopedAllowBlockingForTesting allow_blocking;
  AllowDuringCancelApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  service_->SetTimeoutsForTesting(base::Seconds(5), base::Milliseconds(100));
  EnableService();
  for (bool disconnect : {false, true}) {
    auto client = ConnectClient();
    ASSERT_TRUE(client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(client->Read());
    ASSERT_TRUE(
        client->Send(ToolCall("save", "save_skill", SaveSkillArguments())));
    if (disconnect) {
      ASSERT_TRUE(base::test::RunUntil(
          [&] { return approval.has_pending_request(); }));
      client->Disconnect();
      ASSERT_TRUE(base::test::RunUntil(
          [&] { return approval.cancelled_request_count() == 2; }));
    } else {
      auto response = client->Read();
      ASSERT_TRUE(response);
      EXPECT_EQ("AUTHORIZATION_TIMEOUT",
                *response->FindStringByDottedPath("result.error.code"));
      EXPECT_EQ(1u, approval.cancelled_request_count());
    }
  }
  base::test::TestFuture<std::vector<SkillRegistryEntry>> registry;
  DaoAgentSkillServiceFactory::GetForProfile(browser()->GetProfile())
      ->GetSkillRegistry(registry.GetCallback());
  ASSERT_TRUE(registry.Wait());
  EXPECT_FALSE(
      base::PathExists(SavedSkillPath(browser()->GetProfile(), "example.com")));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SaveSkillRejectsSymlinkDestinations) {
  base::ScopedAllowBlockingForTesting allow_blocking;
  base::ScopedTempDir temp;
  ASSERT_TRUE(temp.CreateUniqueTempDir());
  const auto outside = temp.GetPath().AppendASCII("outside");
  ASSERT_TRUE(base::CreateDirectory(outside));
  const auto original = outside.AppendASCII("SKILL.md");
  ASSERT_TRUE(base::WriteFile(original, "Keep these instructions."));
  const std::vector<std::string> destinations = {
      "DaoAgentSkills", "DaoAgentSkills/user", "DaoAgentSkills/user/hosts",
      "DaoAgentSkills/user/hosts/example.com",
      "DaoAgentSkills/user/hosts/example.com/publishing",
      "DaoAgentSkills/user/hosts/example.com/publishing/SKILL.md"};
  for (size_t i = 0; i < destinations.size(); ++i) {
    SCOPED_TRACE(destinations[i]);
    const auto profile = temp.GetPath().AppendASCII(std::to_string(i));
    DaoAgentSkillService skills(profile);
    base::test::TestFuture<std::vector<SkillRegistryEntry>> registry;
    skills.GetSkillRegistry(registry.GetCallback());
    ASSERT_TRUE(registry.Wait());
    const auto target = profile.AppendASCII(destinations[i]);
    ASSERT_TRUE(base::DeletePathRecursively(target));
    ASSERT_TRUE(base::CreateDirectory(target.DirName()));
    ASSERT_TRUE(base::CreateSymbolicLink(
        i == destinations.size() - 1 ? original : outside, target));
    base::test::TestFuture<bool> saved;
    skills.SaveUserSkill("publishing", kSavedSkillMd, "example.com",
                         saved.GetCallback());
    EXPECT_FALSE(saved.Get());
    EXPECT_TRUE(base::IsLink(target));
    std::string contents;
    ASSERT_TRUE(base::ReadFileToString(original, &contents));
    EXPECT_EQ("Keep these instructions.", contents);
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SpaceConsentSurvivesReconnectWithoutRenewal) {
  base::SimpleTestTickClock clock;
  clock.SetNowTicks(base::TimeTicks::Now());
  service_->SetSpaceApprovalClockForTesting(&clock);
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall("first", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 1);
  approval.Resolve(true);
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  client->Disconnect();

  clock.Advance(base::Minutes(59));
  client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall("reconnected", "list_spaces")));
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  EXPECT_EQ(1u, approval.request_count());

  // Reconnecting at minute 59 must not extend the original deadline.
  clock.Advance(base::Minutes(1));
  ASSERT_TRUE(client->Send(ToolCall("expired", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 2);
  approval.Resolve(false);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("error.code"));
  service_->SetSpaceApprovalClockForTesting(nullptr);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SpaceConsentIsSeparateFromPagesNamesAndProfiles) {
  base::SimpleTestTickClock clock;
  clock.SetNowTicks(base::TimeTicks::Now());
  service_->SetSpaceApprovalClockForTesting(&clock);
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall("spaces", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 1);
  approval.Resolve(true);
  ASSERT_TRUE(client->Read());
  // Space approval grants neither a user window nor any existing page.
  ASSERT_NO_FATAL_FAILURE(ApproveWindow(client.get(), &approval));
  EXPECT_EQ(2u, approval.request_count());
  EXPECT_FALSE(approval.request().background_space);
  ASSERT_NO_FATAL_FAILURE(
      ApprovePage(client.get(), &approval,
                  browser()->tab_strip_model()->GetActiveWebContents()));
  EXPECT_EQ(1u, approval.page_request_count());

  auto other = ConnectClient();
  auto hello = HelloRequest(nonce());
  hello.SetByDottedPath("params.client.name", "Another agent");
  ASSERT_TRUE(other->Send(std::move(hello)));
  ASSERT_TRUE(other->Read());
  ASSERT_TRUE(other->Send(ToolCall("different-name", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 3);
  approval.Resolve(false);
  ASSERT_TRUE(other->Read());

  ProfileManager* profile_manager = g_browser_process->profile_manager();
  Profile& secondary = profiles::testing::CreateProfileSync(
      profile_manager, profile_manager->GenerateNextProfileDirectoryPath());
  BrowserWindowInterface* secondary_browser = CreateBrowser(&secondary);
  secondary_browser->GetWindow()->Show();
  ui_test_utils::WaitForBrowserSetLastActive(secondary_browser);
  auto different_profile = ConnectClient();
  ASSERT_TRUE(different_profile->Send(HelloRequest(nonce())));
  ASSERT_TRUE(different_profile->Read());
  ASSERT_TRUE(different_profile->Send(
      ToolCall("different-profile", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 4);
  EXPECT_EQ(secondary_browser, approval.browser());
  approval.Resolve(false);
  ASSERT_TRUE(different_profile->Read());

  // Renewing an existing connection keeps its original profile.
  clock.Advance(base::Hours(1));
  ASSERT_TRUE(client->Send(ToolCall("renew-original-profile", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 5);
  EXPECT_EQ(browser(), approval.browser());
  approval.Resolve(false);
  ASSERT_TRUE(client->Read());
  service_->SetSpaceApprovalClockForTesting(nullptr);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SpaceConsentCoalescesPendingConnectionsAndClearsOnDisable) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto first = ConnectClient();
  auto second = ConnectClient();
  ASSERT_TRUE(first->Send(HelloRequest(nonce())));
  ASSERT_TRUE(first->Read());
  ASSERT_TRUE(second->Send(HelloRequest(nonce())));
  ASSERT_TRUE(second->Read());
  ASSERT_TRUE(first->Send(ToolCall("first", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 1);
  ASSERT_TRUE(second->Send(ToolCall("second", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 2);
  approval.ResolveAt(0, true);
  auto response = first->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  response = second->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  EXPECT_EQ(1u, approval.cancelled_connection_ids().size());

  service_->SetEnabled(false);
  // A delayed dialog callback must not restore a revoked grant.
  approval.ResolveAt(1, true);
  EnableService();
  auto replacement = ConnectClient();
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce())));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(ToolCall("after-disable", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 3);
  approval.Resolve(false);
  response = replacement->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("error.code"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SpaceApprovalTimeoutCannotReenterAsAllowed) {
  AllowDuringCancelApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  service_->SetTimeoutsForTesting(base::Seconds(5), base::Milliseconds(100));
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall("timeout", "list_spaces")));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("AUTHORIZATION_TIMEOUT",
            *response->FindStringByDottedPath("error.code"));

  FakeApprovalDelegate replacement_approval;
  service_->SetApprovalDelegate(&replacement_approval);
  service_->SetTimeoutsForTesting(base::Seconds(5), base::Seconds(30));
  auto replacement = ConnectClient();
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce())));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(ToolCall("after-timeout", "list_spaces")));
  WaitForApprovalRequestCount(&replacement_approval, 1);
  replacement_approval.Resolve(false);
  ASSERT_TRUE(replacement->Read());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       StopControlCannotRestoreSpaceConsentDuringCancellation) {
  base::SimpleTestTickClock clock;
  clock.SetNowTicks(base::TimeTicks::Now());
  service_->SetSpaceApprovalClockForTesting(&clock);
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  ASSERT_TRUE(client->Send(ToolCall("spaces", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 2);
  approval.Resolve(true);
  ASSERT_TRUE(client->Read());

  clock.Advance(base::Hours(1));
  AllowDuringCancelApprovalDelegate cancel_approval;
  service_->SetApprovalDelegate(&cancel_approval);
  ASSERT_TRUE(client->Send(ToolCall("renew", "list_spaces")));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return cancel_approval.has_pending_request(); }));
  const auto connections = service_->GetConnections();
  ASSERT_EQ(1u, connections.size());
  service_->StopControl(connections.front().connection_id);
  WaitUntilListeningWithoutClient();

  service_->SetApprovalDelegate(&approval);
  auto replacement = ConnectClient();
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce())));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(ToolCall("after-stop", "list_spaces")));
  WaitForApprovalRequestCount(&approval, 3);
  approval.Resolve(false);
  ASSERT_TRUE(replacement->Read());
  service_->SetSpaceApprovalClockForTesting(nullptr);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       SpaceCallsWorkWhileLittleDaoIsActiveAndReuseRegularWindow) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();

  BrowserWindowInterface* little_dao = DaoLittleDaoController::OpenInLittleDao(
      browser()->GetProfile(), embedded_test_server()->GetURL("/title1.html"));
  ASSERT_NE(nullptr, little_dao);
  ASSERT_EQ(BrowserWindowInterface::TYPE_POPUP, little_dao->GetType());
  little_dao->GetWindow()->Activate();
  ui_test_utils::WaitForBrowserSetLastActive(little_dao);
  ASSERT_EQ(little_dao,
            GlobalBrowserCollection::GetInstance()->GetLastActiveBrowser());

  auto count_user_normal_windows = []() {
    size_t count = 0;
    ForEachCurrentBrowserWindowInterfaceOrderedByActivation(
        [&](BrowserWindowInterface* candidate) {
          if (candidate->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
              !DaoAgentSpaceService::IsAgentSpaceBrowser(candidate)) {
            ++count;
          }
          return true;
        });
    return count;
  };
  ASSERT_EQ(1u, count_user_normal_windows());

  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall(
      "create-from-little-dao", "create_space",
      base::DictValue().Set("name", "Mini Dao background task"))));
  WaitForApprovalRequestCount(&approval, 1u);
  EXPECT_TRUE(approval.request().background_space);
  EXPECT_EQ(browser(), approval.browser());
  EXPECT_EQ(1u, count_user_normal_windows());
  approval.Resolve(true);

  auto response = client->Read();
  ASSERT_TRUE(response);
  const std::string* space_id =
      response->FindStringByDottedPath("result.data.space_id");
  ASSERT_TRUE(space_id) << response->DebugString();

  // Re-activate Mini Dao and verify a new connection reuses the one-hour grant
  // without opening another window or prompting again.
  little_dao->GetWindow()->Activate();
  ui_test_utils::WaitForBrowserSetLastActive(little_dao);
  auto followup = ConnectClient();
  ASSERT_TRUE(followup->Send(HelloRequest(nonce())));
  ASSERT_TRUE(followup->Read());
  ASSERT_TRUE(followup->Send(ToolCall(
      "info-from-little-dao", "get_page_info",
      base::DictValue().Set("space_id", *space_id))));
  response = followup->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(true, response->FindBoolByDottedPath("result.ok"))
      << response->DebugString();
  EXPECT_EQ(1u, approval.request_count());
  EXPECT_EQ(1u, count_user_normal_windows());

  // Existing-window Dao Browser calls remain restricted to regular windows.
  auto page_client = ConnectClient();
  ASSERT_TRUE(page_client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(page_client->Read());
  ASSERT_TRUE(page_client->Send(ToolCall("page-list", "list_tabs")));
  response = page_client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("error.code"))
      << response->DebugString();
  EXPECT_EQ("TARGET_FORBIDDEN", *response->FindStringByDottedPath("error.code"));
  EXPECT_EQ(1u, approval.request_count());

  DaoAgentSpaceService::GetForProfile(browser()->GetProfile())->Stop(*space_id);
  CloseBrowserSynchronously(little_dao);
}

IN_PROC_BROWSER_TEST_F(
    DaoMcpServiceBrowserTest,
    SpaceCallsWorkWithoutRegularWindowWhenOnlyLittleDaoIsOpen) {
  EnableService();

  Profile* profile = browser()->GetProfile();
  BrowserWindowInterface* little_dao = DaoLittleDaoController::OpenInLittleDao(
      profile, embedded_test_server()->GetURL("/title1.html"));
  ASSERT_NE(nullptr, little_dao);
  CloseBrowserSynchronously(browser());

  auto count_user_normal_windows = []() {
    size_t count = 0;
    ForEachCurrentBrowserWindowInterfaceOrderedByActivation(
        [&](BrowserWindowInterface* candidate) {
          if (candidate->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
              !DaoAgentSpaceService::IsAgentSpaceBrowser(candidate)) {
            ++count;
          }
          return true;
        });
    return count;
  };
  ASSERT_EQ(0u, count_user_normal_windows());

  BrowserWindowInterface* approval_browser = nullptr;
  {
    FakeApprovalDelegate approval;
    service_->SetApprovalDelegate(&approval);

    // Already-authorized calls run silently without creating a regular window.
    service_->SetSpaceYoloModeEnabled(true);
    auto yolo_client = ConnectClient();
    ASSERT_TRUE(yolo_client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(yolo_client->Read());
    ASSERT_TRUE(yolo_client->Send(ToolCall(
        "yolo-create", "create_space",
        base::DictValue().Set("name", "Silent background task"))));
    auto response = yolo_client->Read();
    ASSERT_TRUE(response);
    const std::string* space_id =
        response->FindStringByDottedPath("result.data.space_id");
    ASSERT_TRUE(space_id) << response->DebugString();
    EXPECT_EQ(0u, approval.request_count());
    EXPECT_EQ(0u, count_user_normal_windows());
    DaoAgentSpaceService::GetForProfile(profile)->Stop(*space_id);

    // When approval is required and no regular window exists, Dao opens one for
    // that profile to host the approval dialog.
    service_->SetSpaceYoloModeEnabled(false);
    auto approval_client = ConnectClient();
    ASSERT_TRUE(approval_client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(approval_client->Read());
    ASSERT_TRUE(
        approval_client->Send(ToolCall("needs-approval", "list_spaces")));
    WaitForApprovalRequestCount(&approval, 1u);
    EXPECT_TRUE(approval.request().background_space);
    approval_browser = approval.browser();
    ASSERT_NE(nullptr, approval_browser);
    EXPECT_EQ(BrowserWindowInterface::TYPE_NORMAL, approval_browser->GetType());
    EXPECT_EQ(profile, approval_browser->GetProfile());
    EXPECT_FALSE(DaoAgentSpaceService::IsAgentSpaceBrowser(approval_browser));
    EXPECT_EQ(1u, count_user_normal_windows());
    approval.Resolve(true);
    response = approval_client->Read();
    ASSERT_TRUE(response);
    EXPECT_EQ(true, response->FindBoolByDottedPath("result.ok"))
        << response->DebugString();

    service_->SetApprovalDelegate(nullptr);
  }

  SetBrowser(CreateBrowser(profile));
  CloseBrowserSynchronously(approval_browser);
  CloseBrowserSynchronously(little_dao);
}

IN_PROC_BROWSER_TEST_F(
    DaoMcpServiceBrowserTest,
    SpaceCallsFallBackToSoleLoadedProfileAndFailClosedWhenAmbiguous) {
  EnableService();

  Profile* profile = browser()->GetProfile();
  BrowserWindowInterface* incognito = CreateIncognitoBrowser(profile);
  ASSERT_NE(nullptr, incognito);
  CloseBrowserSynchronously(browser());

  auto count_user_normal_windows = []() {
    size_t count = 0;
    ForEachCurrentBrowserWindowInterfaceOrderedByActivation(
        [&](BrowserWindowInterface* candidate) {
          if (candidate->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
              !candidate->GetProfile()->IsOffTheRecord() &&
              !DaoAgentSpaceService::IsAgentSpaceBrowser(candidate)) {
            ++count;
          }
          return true;
        });
    return count;
  };
  ASSERT_EQ(0u, count_user_normal_windows());

  BrowserWindowInterface* secondary_little_dao = nullptr;
  BrowserWindowInterface* secondary_approval_browser = nullptr;
  {
    FakeApprovalDelegate approval;
    service_->SetApprovalDelegate(&approval);

    // With only an Incognito window open and a single loaded regular profile,
    // authorized Dao Lite calls use that regular profile without opening a
    // window.
    service_->SetSpaceYoloModeEnabled(true);
    auto single_profile_client = ConnectClient();
    ASSERT_TRUE(single_profile_client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(single_profile_client->Read());
    ASSERT_TRUE(
        single_profile_client->Send(ToolCall("single-profile", "list_spaces")));
    auto response = single_profile_client->Read();
    ASSERT_TRUE(response);
    EXPECT_EQ(true, response->FindBoolByDottedPath("result.ok"))
        << response->DebugString();
    EXPECT_EQ(0u, approval.request_count());
    EXPECT_EQ(0u, count_user_normal_windows());

    // With multiple loaded regular profiles and no open regular-profile window,
    // Dao Lite fails closed instead of guessing a profile.
    ProfileManager* profile_manager = g_browser_process->profile_manager();
    ASSERT_NE(nullptr, profile_manager);
    Profile& secondary = profiles::testing::CreateProfileSync(
        profile_manager, profile_manager->GenerateNextProfileDirectoryPath());
    size_t regular_profile_count = 0;
    for (Profile* loaded : profile_manager->GetLoadedProfiles()) {
      if (loaded->IsRegularProfile()) {
        ++regular_profile_count;
      }
    }
    ASSERT_GE(regular_profile_count, 2u);

    auto ambiguous_client = ConnectClient();
    ASSERT_TRUE(ambiguous_client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(ambiguous_client->Read());
    ASSERT_TRUE(ambiguous_client->Send(ToolCall("ambiguous", "list_spaces")));
    response = ambiguous_client->Read();
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->FindStringByDottedPath("error.code"))
        << response->DebugString();
    EXPECT_EQ("TARGET_GONE", *response->FindStringByDottedPath("error.code"));
    EXPECT_EQ(0u, approval.request_count());
    EXPECT_EQ(0u, count_user_normal_windows());

    // Opening Mini Dao in the secondary profile disambiguates the profile and
    // creates a regular approval window for that exact profile when approval is
    // needed.
    service_->SetSpaceYoloModeEnabled(false);
    secondary_little_dao = DaoLittleDaoController::OpenInLittleDao(
        &secondary, embedded_test_server()->GetURL("/title1.html"));
    ASSERT_NE(nullptr, secondary_little_dao);
    secondary_little_dao->GetWindow()->Activate();
    ui_test_utils::WaitForBrowserSetLastActive(secondary_little_dao);

    auto secondary_client = ConnectClient();
    ASSERT_TRUE(secondary_client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(secondary_client->Read());
    ASSERT_TRUE(
        secondary_client->Send(ToolCall("secondary-lite", "list_spaces")));
    WaitForApprovalRequestCount(&approval, 1u);
    secondary_approval_browser = approval.browser();
    ASSERT_NE(nullptr, secondary_approval_browser);
    EXPECT_EQ(&secondary, secondary_approval_browser->GetProfile());
    EXPECT_EQ(BrowserWindowInterface::TYPE_NORMAL,
              secondary_approval_browser->GetType());
    approval.Resolve(false);
    response = secondary_client->Read();
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->FindStringByDottedPath("error.code"))
        << response->DebugString();
    EXPECT_EQ("AUTHORIZATION_DENIED",
              *response->FindStringByDottedPath("error.code"));

    service_->SetApprovalDelegate(nullptr);
  }

  SetBrowser(CreateBrowser(profile));
  CloseBrowserSynchronously(secondary_approval_browser);
  CloseBrowserSynchronously(secondary_little_dao);
  CloseBrowserSynchronously(incognito);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       RejectsBadNonceBeforeApproval) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  ASSERT_EQ(DaoMcpStatus::kListening, service_->GetStatus().state);
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);

  ASSERT_TRUE(client->Send(HelloRequest("not-the-runtime-nonce")));
  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("AUTHORIZATION_DENIED", *error->FindString("code"));
  EXPECT_FALSE(approval.has_pending_request());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       CorrelatesUnsupportedVersionError) {
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  const std::string request_id(kDaoMcpMaxRequestIdBytes, 'v');
  ASSERT_TRUE(client->Send(base::DictValue()
                               .Set("version", kDaoMcpIpcVersion + 1)
                               .Set("id", request_id)
                               .Set("method", "hello")
                               .Set("params", base::DictValue())));

  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(request_id, *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("IPC_VERSION_UNSUPPORTED", *error->FindString("code"));
  EXPECT_LE(client->last_read_line_bytes(), kDaoMcpMaxLineBytes + 1);
  WaitUntilListeningWithoutClient();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       CorrelatesMalformedEnvelopeError) {
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(base::DictValue()
                               .Set("version", kDaoMcpIpcVersion)
                               .Set("id", "malformed-1")
                               .Set("method", base::ListValue())
                               .Set("params", base::DictValue())));

  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("malformed-1", *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("INVALID_ARGUMENT", *error->FindString("code"));
  WaitUntilListeningWithoutClient();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       IdleDiscoveryDoesNotStartApprovalOrExpireConnection) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  service_->SetTimeoutsForTesting(base::Seconds(5), base::Milliseconds(100));
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);

  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  EXPECT_FALSE(approval.has_pending_request());
  EXPECT_EQ(DaoMcpStatus::kListening, service_->GetStatus().state);

  base::RunLoop idle;
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE, idle.QuitClosure(), base::Milliseconds(200));
  idle.Run();
  EXPECT_EQ(0u, approval.request_count());

  ASSERT_TRUE(client->Send(base::DictValue()
                               .Set("version", kDaoMcpIpcVersion)
                               .Set("id", "list-1")
                               .Set("method", "tools/list")
                               .Set("params", base::DictValue())));
  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  const base::DictValue* result = response->FindDict("result");
  ASSERT_TRUE(result);
  const base::ListValue* tools = result->FindList("tools");
  ASSERT_TRUE(tools);
  EXPECT_EQ(44u, tools->size());
  for (const base::Value& tool : *tools) {
    const base::DictValue* reason =
        tool.GetDict().FindDictByDottedPath("inputSchema.properties.reason");
    ASSERT_TRUE(reason);
    EXPECT_EQ("string", *reason->FindString("type"));
    EXPECT_EQ(1, reason->FindInt("minLength"));
    EXPECT_EQ(1024, reason->FindInt("maxLength"));
  }

  auto find_tool = [](const base::ListValue& tool_list,
                      std::string_view name) -> const base::DictValue* {
    for (const base::Value& value : tool_list) {
      const base::DictValue* tool = value.GetIfDict();
      const std::string* tool_name = tool ? tool->FindString("name") : nullptr;
      if (tool_name && *tool_name == name) {
        return tool;
      }
    }
    return nullptr;
  };
  for (const auto* name : {"get_site_skills", "save_skill"}) {
    const base::DictValue* skills_tool = find_tool(*tools, name);
    ASSERT_TRUE(skills_tool);
    const base::ListValue* skills_required =
        skills_tool->FindListByDottedPath("inputSchema.required");
    ASSERT_TRUE(skills_required);
    EXPECT_TRUE(std::ranges::any_of(
        *skills_required, [](const base::Value& value) {
          return value.is_string() && value.GetString() == "reason";
        }));
    EXPECT_FALSE(
        skills_tool->FindByDottedPath("inputSchema.properties.tab_id"));
    EXPECT_FALSE(
        skills_tool->FindByDottedPath("inputSchema.properties.space_id"));
  }
  const base::DictValue* get_site_skills_tool =
      find_tool(*tools, "get_site_skills");
  ASSERT_TRUE(get_site_skills_tool);
  const std::string* site_skills_reason_description =
      get_site_skills_tool->FindStringByDottedPath(
          "inputSchema.properties.reason.description");
  ASSERT_TRUE(site_skills_reason_description);
  EXPECT_NE(std::string::npos,
            site_skills_reason_description->find(
                "why you need to read existing saved skills for this site"));
  EXPECT_NE(std::string::npos,
            site_skills_reason_description->find(
                "rather than generically describing browsing or fetching site "
                "information"));
  const base::DictValue* access = find_tool(*tools, "request_tab_access");
  ASSERT_TRUE(access);
  EXPECT_TRUE(access->FindDictByDottedPath("inputSchema.properties.tab_title"));
  const auto* access_reason = access->FindStringByDottedPath(
      "inputSchema.properties.reason.description");
  ASSERT_TRUE(access_reason);
  EXPECT_NE(std::string::npos, access_reason->find("which tab to select"));
  const base::DictValue* page_tool = find_tool(*tools, "get_page_info");
  const base::DictValue* list_tool = find_tool(*tools, "list_tabs");
  ASSERT_TRUE(list_tool);
  EXPECT_EQ("string", *list_tool->FindStringByDottedPath(
                          "inputSchema.properties.tab_id.type"));
  ASSERT_NE(nullptr, page_tool);
  EXPECT_EQ("string", *page_tool->FindStringByDottedPath(
                          "inputSchema.properties.tab_id.type"));
  const base::ListValue* page_required =
      page_tool->FindListByDottedPath("inputSchema.required");
  ASSERT_NE(nullptr, page_required);
  EXPECT_FALSE(std::ranges::any_of(
      *page_required, [](const base::Value& value) {
        return value.is_string() && value.GetString() == "tab_id";
      }));

  const base::DictValue* switch_tool = find_tool(*tools, "switch_tab");
  ASSERT_NE(nullptr, switch_tool);
  EXPECT_EQ("string", *switch_tool->FindStringByDottedPath(
                          "inputSchema.properties.tab_id.type"));
  const base::ListValue* switch_required =
      switch_tool->FindListByDottedPath("inputSchema.required");
  ASSERT_NE(nullptr, switch_required);
  EXPECT_FALSE(std::ranges::any_of(
      *switch_required, [](const base::Value& value) {
        return value.is_string() && value.GetString() == "tab_id";
      }));

  ASSERT_TRUE(client->Send(PageApprovalCall("call-after-idle-discovery")));
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.has_pending_request(); }));
  EXPECT_EQ(1u, approval.request_count());
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       DefersTargetSelectionUntilFirstToolCall) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), GURL("chrome://settings/dao")));
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);

  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  std::optional<base::DictValue> hello_response = client->Read();
  ASSERT_TRUE(hello_response);
  ASSERT_TRUE(hello_response->FindDict("result"));
  EXPECT_FALSE(approval.has_pending_request());
  EXPECT_EQ(DaoMcpStatus::kListening, service_->GetStatus().state);

  ASSERT_TRUE(client->Send(base::DictValue()
                               .Set("version", kDaoMcpIpcVersion)
                               .Set("id", "list-before-target")
                               .Set("method", "tools/list")
                               .Set("params", base::DictValue())));
  std::optional<base::DictValue> list_response = client->Read();
  ASSERT_TRUE(list_response);
  const base::ListValue* tools =
      list_response->FindListByDottedPath("result.tools");
  ASSERT_TRUE(tools);
  EXPECT_EQ(44u, tools->size());
  EXPECT_FALSE(approval.has_pending_request());

  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL("about:blank")));
  ASSERT_TRUE(client->Send(PageApprovalCall("call-after-discovery")));
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.has_pending_request(); }));
  EXPECT_EQ(browser(), approval.browser());
  approval.Resolve(true);

  std::optional<base::DictValue> call_response = client->Read();
  ASSERT_TRUE(call_response);
  EXPECT_TRUE(call_response->FindDict("result"));
  EXPECT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       MaximumRequestIdProducesBoundedSuccess) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  const std::string request_id(kDaoMcpMaxRequestIdBytes, 's');
  ASSERT_TRUE(client->Send(base::DictValue()
                               .Set("version", kDaoMcpIpcVersion)
                               .Set("id", request_id)
                               .Set("method", "tools/list")
                               .Set("params", base::DictValue())));

  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(request_id, *response->FindString("id"));
  EXPECT_TRUE(response->FindDict("result"));
  EXPECT_LE(client->last_read_line_bytes(), kDaoMcpMaxLineBytes + 1);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ApprovalRequiresReasonAndPreservesRequestMetadata) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());

  base::ListValue invalid_reasons;
  invalid_reasons.Append(base::Value());
  invalid_reasons.Append(42);
  invalid_reasons.Append("");
  invalid_reasons.Append(" \t\n\xE3\x80\x80");
  invalid_reasons.Append(std::string(1025, 'x'));
  for (const base::Value& reason : invalid_reasons) {
    auto call = ToolCall("invalid-reason");
    auto* arguments = call.FindDictByDottedPath("params.arguments");
    if (reason.is_none()) {
      arguments->Remove("reason");
    } else {
      arguments->Set("reason", reason.Clone());
    }
    ASSERT_TRUE(client->Send(std::move(call)));
    auto response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_EQ("INVALID_ARGUMENT",
              *response->FindStringByDottedPath("error.code"));
    EXPECT_EQ(0u, approval.request_count());
    EXPECT_EQ(0u, service_->active_tool_call_count_for_testing());
    EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
  }

  const base::Time before_request = base::Time::Now();
  ASSERT_TRUE(client->Send(ToolCall(
      "first", "get_page_info",
      base::DictValue()
          .Set("reason", "Read the page to answer the user's question.")
          .Set("tab_id",
               GetOrCreateSidebarTabId(
                   browser()->tab_strip_model()->GetActiveWebContents())))));
  WaitForApprovalRequestCount(&approval, 1);
  EXPECT_EQ("Test MCP Client", approval.request().client.name);
  EXPECT_EQ("1.0", approval.request().client.version);
  EXPECT_EQ("Read the page to answer the user's question.",
            approval.request().reason);
  const base::Time requested_at = approval.request().requested_at;
  EXPECT_GE(requested_at, before_request);
  EXPECT_LE(requested_at, base::Time::Now());

  ASSERT_TRUE(client->Send(
      ToolCall("queued", "get_page_info",
               base::DictValue().Set("reason", "A different reason."))));
  ASSERT_TRUE(base::test::RunUntil(
      [this] { return service_->active_tool_call_count_for_testing() == 2; }));
  EXPECT_EQ(1u, approval.request_count());
  EXPECT_EQ(requested_at, approval.request().requested_at);
  EXPECT_EQ("Read the page to answer the user's question.",
            approval.request().reason);
  approval.Resolve(true);
  for (int i = 0; i < 2; ++i) {
    auto response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_TRUE(response->FindDict("result"));
  }

  auto follow_up = ToolCall("follow-up");
  follow_up.FindDictByDottedPath("params.arguments")->Remove("reason");
  ASSERT_TRUE(client->Send(std::move(follow_up)));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindDict("result"));
  EXPECT_EQ(1u, approval.request_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ToolCallWaitsForApprovalAndUsesExternalLease) {
  PrefService* profile_prefs = browser()->GetProfile()->GetPrefs();
  ResetDaoMcpUsageStats(profile_prefs, base::Time::Now());
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(
      base::DictValue()
          .Set("version", kDaoMcpIpcVersion)
          .Set("id", "call-1")
          .Set("method", "tools/call")
          .Set("params",
               base::DictValue()
                   .Set("name", "get_page_info")
                   .Set("arguments",
                        base::DictValue()
                            .Set("tab_id", GetOrCreateSidebarTabId(
                                               browser()
                                                   ->tab_strip_model()
                                                   ->GetActiveWebContents()))
                            .Set("reason",
                                 "Inspect the page for the requested task.")
                            .Set("tab_id",
                                 GetOrCreateSidebarTabId(
                                     browser()
                                         ->tab_strip_model()
                                         ->GetActiveWebContents()))))));

  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.has_pending_request(); }));
  EXPECT_EQ(0.0, BuildDaoMcpUsageStats(profile_prefs)
                     .FindDouble("totalCalls")
                     .value_or(-1.0));
  approval.Resolve(true);

  ASSERT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  const base::DictValue* result = response->FindDict("result");
  ASSERT_TRUE(result);
  EXPECT_EQ(true, result->FindBool("ok"));
  EXPECT_FALSE(result->contains("error"));

  const base::DictValue usage = BuildDaoMcpUsageStats(profile_prefs);
  EXPECT_EQ(1.0, usage.FindDouble("totalCalls").value_or(-1.0));
  ASSERT_TRUE(usage.FindDict("toolCalls"));
  EXPECT_EQ(1.0, usage.FindDict("toolCalls")
                     ->FindDouble("get_page_info")
                     .value_or(-1.0));

  ASSERT_TRUE(client->Send(
      ToolCall("call-invalid", "execute_script", base::DictValue())));
  std::optional<base::DictValue> invalid_response = client->Read();
  ASSERT_TRUE(invalid_response);
  ASSERT_TRUE(invalid_response->FindStringByDottedPath("error.code"));
  EXPECT_EQ("INVALID_ARGUMENT",
            *invalid_response->FindStringByDottedPath("error.code"));
  EXPECT_FALSE(invalid_response->contains("result"));
  EXPECT_EQ(1.0, BuildDaoMcpUsageStats(profile_prefs)
                     .FindDouble("totalCalls")
                     .value_or(-1.0));

  ASSERT_TRUE(client->Send(
      ToolCall("call-failed", "execute_script",
               base::DictValue().Set("code", "throw new Error('expected')"))));
  std::optional<base::DictValue> failed_response = client->Read();
  ASSERT_TRUE(failed_response);
  const base::DictValue* failed_result = failed_response->FindDict("result");
  ASSERT_TRUE(failed_result);
  EXPECT_FALSE(failed_result->FindBool("ok").value_or(true));

  const base::DictValue usage_after_failure =
      BuildDaoMcpUsageStats(profile_prefs);
  EXPECT_EQ(2.0,
            usage_after_failure.FindDouble("totalCalls").value_or(-1.0));
  ASSERT_TRUE(usage_after_failure.FindDict("toolCalls"));
  EXPECT_EQ(1.0, usage_after_failure.FindDict("toolCalls")
                     ->FindDouble("execute_script")
                     .value_or(-1.0));

  ResetDaoMcpUsageStats(profile_prefs, base::Time::Now());
  const base::DictValue reset_usage = BuildDaoMcpUsageStats(profile_prefs);
  EXPECT_EQ(0.0, reset_usage.FindDouble("totalCalls").value_or(-1.0));
  ASSERT_TRUE(reset_usage.FindDict("toolCalls"));
  EXPECT_TRUE(reset_usage.FindDict("toolCalls")->empty());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       CancelsToolCallQueuedForApprovalExactlyOnce) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  std::vector<base::DictValue> batch;
  batch.push_back(PageApprovalCall("call-pending"));
  batch.push_back(CancelRequest("call-pending", "cancel-pending"));
  ASSERT_TRUE(client->SendBatch(std::move(batch)));

  std::optional<base::DictValue> call_response = client->Read();
  ASSERT_TRUE(call_response);
  EXPECT_EQ("call-pending", *call_response->FindString("id"));
  const base::DictValue* error = call_response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("TOOL_CANCELLED", *error->FindString("code"));
  std::optional<base::DictValue> cancel_response = client->Read();
  ASSERT_TRUE(cancel_response);
  EXPECT_EQ("cancel-pending", *cancel_response->FindString("id"));
  ASSERT_TRUE(client->Send(base::DictValue()
                               .Set("version", kDaoMcpIpcVersion)
                               .Set("id", "list-after-cancel")
                               .Set("method", "tools/list")
                               .Set("params", base::DictValue())));
  std::optional<base::DictValue> list_response = client->Read();
  ASSERT_TRUE(list_response);
  EXPECT_EQ("list-after-cancel", *list_response->FindString("id"));
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       CancelsExecutingToolCallExactlyOnce) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);
  std::vector<base::DictValue> batch;
  batch.push_back(
      ToolCall("call-active", "execute_script",
               base::DictValue().Set("code", "new Promise(() => {})")));
  batch.push_back(CancelRequest("call-active", "cancel-active"));
  ASSERT_TRUE(client->SendBatch(std::move(batch)));

  std::optional<base::DictValue> first_response = client->Read();
  std::optional<base::DictValue> second_response = client->Read();
  ASSERT_TRUE(first_response);
  ASSERT_TRUE(second_response);
  std::array<base::DictValue, 2> responses = {std::move(*first_response),
                                              std::move(*second_response)};
  const base::DictValue* call_response = nullptr;
  const base::DictValue* cancel_response = nullptr;
  for (const base::DictValue& response : responses) {
    const std::string* id = response.FindString("id");
    ASSERT_TRUE(id);
    if (*id == "call-active") {
      call_response = &response;
    } else if (*id == "cancel-active") {
      cancel_response = &response;
    }
  }
  ASSERT_TRUE(call_response);
  ASSERT_TRUE(cancel_response);
  const base::DictValue* result = call_response->FindDict("result");
  ASSERT_TRUE(result);
  EXPECT_EQ(false, result->FindBool("ok"));
  const base::DictValue* error = result->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("TOOL_CANCELLED", *error->FindString("code"));

  ASSERT_TRUE(client->Send(base::DictValue()
                               .Set("version", kDaoMcpIpcVersion)
                               .Set("id", "list-after-active-cancel")
                               .Set("method", "tools/list")
                               .Set("params", base::DictValue())));
  std::optional<base::DictValue> list_response = client->Read();
  ASSERT_TRUE(list_response);
  EXPECT_EQ("list-after-active-cancel", *list_response->FindString("id"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpControlBannerTest,
                       FirstToolCallSnapshotsOneExactBrowserBeforeFocusChanges) {
  BrowserWindowInterface* authorized_browser = browser();
  const std::string authorized_url = authorized_browser->tab_strip_model()
                                         ->GetActiveWebContents()
                                         ->GetLastCommittedURL()
                                         .spec();
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(ToolCall(
      "authorize-original-window", "get_page_info",
      base::DictValue().Set(
          "tab_id",
          GetOrCreateSidebarTabId(
              browser()->tab_strip_model()->GetActiveWebContents())))));
  WaitForApprovalRequestCount(&approval, 1u);
  ASSERT_EQ(authorized_browser, approval.browser());

  BrowserWindowInterface* other_browser =
      CreateBrowser(authorized_browser->GetProfile());
  other_browser->GetWindow()->Activate();
  approval.Resolve(true);

  EXPECT_EQ(authorized_browser, approval.browser());
  ASSERT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
  EXPECT_EQ(authorized_browser, service_->GetAuthorizedBrowser());
  EXPECT_EQ(authorized_browser->tab_strip_model()->GetActiveWebContents(),
            service_->GetAuthorizedTarget());
  BrowserView* authorized_view =
      BrowserView::GetBrowserViewForBrowser(authorized_browser);
  BrowserView* other_view =
      BrowserView::GetBrowserViewForBrowser(other_browser);
  ASSERT_NE(nullptr, authorized_view);
  ASSERT_NE(nullptr, other_view);
  ASSERT_NE(nullptr, authorized_view->dao_address_bar());
  ASSERT_NE(nullptr, other_view->dao_address_bar());
  EXPECT_TRUE(authorized_view->dao_address_bar()
                  ->mcp_control_button_for_testing()
                  ->GetVisible());
  EXPECT_FALSE(other_view->dao_address_bar()
                   ->mcp_control_button_for_testing()
                   ->GetVisible());
  ASSERT_TRUE(client->Send(
      base::DictValue()
          .Set("version", kDaoMcpIpcVersion)
          .Set("id", "call-original-window")
          .Set("method", "tools/call")
          .Set("params",
               base::DictValue()
                   .Set("name", "get_page_info")
                   .Set("arguments",
                        base::DictValue()
                            .Set("reason",
                                 "Inspect the page for the requested task.")
                            .Set("tab_id",
                                 GetOrCreateSidebarTabId(
                                     browser()
                                         ->tab_strip_model()
                                         ->GetActiveWebContents()))))));
  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  const base::DictValue* result = response->FindDict("result");
  ASSERT_TRUE(result);
  const base::DictValue* data = result->FindDict("data");
  ASSERT_TRUE(data);
  EXPECT_EQ(authorized_url, *data->FindString("url"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpControlBannerTest,
                       RefreshesReplacementTargetAndClearsRemovedTarget) {
  ASSERT_TRUE(
      content::ExecJs(browser()->tab_strip_model()->GetActiveWebContents(),
                      "document.title = 'Original MCP target'"));
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser());
  ASSERT_NE(nullptr, browser_view);
  DaoAddressBarView* address_bar = browser_view->dao_address_bar();
  ASSERT_NE(nullptr, address_bar);
  ASSERT_TRUE(address_bar->mcp_control_button_for_testing()->GetVisible());
  ClickButton(address_bar->mcp_control_button_for_testing());
  DaoMcpControlBannerView* popup =
      address_bar->mcp_control_popup_for_testing();
  ASSERT_NE(nullptr, popup);
  EXPECT_TRUE(HasDescendantLabelText(popup, u"Original MCP target"));
  EXPECT_TRUE(HasDescendantLabelText(
      popup,
      l10n_util::GetStringFUTF16(IDS_DAO_MCP_CONTROL_TAB_COUNT, u"1")));

  auto replacement = content::WebContents::Create(
      content::WebContents::CreateParams(browser()->GetProfile()));
  content::WebContents* replacement_ptr = replacement.get();
  std::unique_ptr<content::WebContents> discarded =
      browser()->tab_strip_model()->DiscardWebContents(
          browser()->tab_strip_model()->GetWebContentsAt(0),
          std::move(replacement));
  ASSERT_TRUE(content::NavigateToURL(
      replacement_ptr, embedded_test_server()->GetURL("/title2.html")));
  base::RunLoop().RunUntilIdle();
  ASSERT_EQ(replacement_ptr, service_->GetAuthorizedTarget());
  EXPECT_EQ(nullptr, address_bar->mcp_control_popup_for_testing());
  ASSERT_TRUE(address_bar->mcp_control_button_for_testing()->GetVisible());
  ClickButton(address_bar->mcp_control_button_for_testing());
  popup = address_bar->mcp_control_popup_for_testing();
  ASSERT_NE(nullptr, popup);
  EXPECT_TRUE(HasDescendantLabelText(popup, u"Title Of Awesomeness"));

  chrome::AddTabAt(browser(), GURL("about:blank"), -1, true);
  const int target_index =
      browser()->tab_strip_model()->GetIndexOfWebContents(replacement_ptr);
  ASSERT_NE(TabStripModel::kNoTab, target_index);
  browser()->tab_strip_model()->DetachAndDeleteWebContentsAt(target_index);
  base::RunLoop().RunUntilIdle();

  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
  EXPECT_FALSE(address_bar->mcp_control_button_for_testing()->GetVisible());
  EXPECT_EQ(nullptr, address_bar->mcp_control_popup_for_testing());
  ClickButton(address_bar->mcp_control_button_for_testing());
  EXPECT_EQ(nullptr, address_bar->mcp_control_popup_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpControlBannerTest,
                       ShowsIndicatorOnlyForControlledActivePage) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());

  DaoAddressBarView* address_bar =
      BrowserView::GetBrowserViewForBrowser(browser())->dao_address_bar();
  ASSERT_NE(nullptr, address_bar);
  views::Button* indicator = address_bar->mcp_control_button_for_testing();
  ASSERT_NE(nullptr, indicator);
  EXPECT_FALSE(indicator->GetVisible());

  ASSERT_NO_FATAL_FAILURE(ApproveWindow(client.get(), &approval));
  ASSERT_TRUE(service_->HasWindowPermission(browser()));
  EXPECT_FALSE(indicator->GetVisible());
  ClickButton(indicator);
  EXPECT_EQ(nullptr, address_bar->mcp_control_popup_for_testing());

  TabStripModel* tabs = browser()->tab_strip_model();
  content::WebContents* target = tabs->GetActiveWebContents();
  ASSERT_NO_FATAL_FAILURE(ApprovePage(client.get(), &approval, target));
  ASSERT_TRUE(indicator->GetVisible());
  ClickButton(indicator);
  ASSERT_NE(nullptr, address_bar->mcp_control_popup_for_testing());

  chrome::AddTabAt(browser(), GURL("about:blank"), -1, true);
  EXPECT_FALSE(indicator->GetVisible());
  EXPECT_EQ(nullptr, address_bar->mcp_control_popup_for_testing());
  ClickButton(indicator);
  EXPECT_EQ(nullptr, address_bar->mcp_control_popup_for_testing());

  tabs->ActivateTabAt(tabs->GetIndexOfWebContents(target));
  ASSERT_TRUE(indicator->GetVisible());
  ClickButton(indicator);
  ASSERT_NE(nullptr, address_bar->mcp_control_popup_for_testing());

  const auto connections = service_->GetConnections();
  ASSERT_EQ(1u, connections.size());
  service_->RevokeTab(connections[0].connection_id,
                      GetOrCreateSidebarTabId(target));
  EXPECT_TRUE(service_->HasWindowPermission(browser()));
  EXPECT_FALSE(indicator->GetVisible());
  EXPECT_EQ(nullptr, address_bar->mcp_control_popup_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpControlBannerTest,
                       ShowsLatestAcceptedToolCall) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser());
  ASSERT_NE(nullptr, browser_view);
  DaoAddressBarView* address_bar = browser_view->dao_address_bar();
  ASSERT_NE(nullptr, address_bar);
  ClickButton(address_bar->mcp_control_button_for_testing());
  DaoMcpControlBannerView* popup =
      address_bar->mcp_control_popup_for_testing();
  ASSERT_NE(nullptr, popup);
  EXPECT_TRUE(HasDescendantLabelText(
      popup, l10n_util::GetStringFUTF16(
                 IDS_DAO_MCP_CONTROL_LATEST_TOOL, u"get_page_info")));

  ASSERT_TRUE(client->Send(
      ToolCall("latest-tool", "execute_script",
               base::DictValue().Set("code", "document.title"))));
  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindDict("result"));

  ASSERT_EQ(popup, address_bar->mcp_control_popup_for_testing());
  EXPECT_TRUE(HasDescendantLabelText(
      popup, l10n_util::GetStringFUTF16(
                 IDS_DAO_MCP_CONTROL_LATEST_TOOL, u"execute_script")));
}

IN_PROC_BROWSER_TEST_F(DaoMcpControlBannerTest,
                       RefreshesPageTitleWithoutClosingPopup) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser());
  ASSERT_NE(nullptr, browser_view);
  DaoAddressBarView* address_bar = browser_view->dao_address_bar();
  ASSERT_NE(nullptr, address_bar);
  ClickButton(address_bar->mcp_control_button_for_testing());
  DaoMcpControlBannerView* popup =
      address_bar->mcp_control_popup_for_testing();
  ASSERT_NE(nullptr, popup);

  content::WebContents* target =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(target, "document.title = 'Renamed MCP page';"));
  ASSERT_TRUE(base::test::RunUntil(
      [target] { return target->GetTitle() == u"Renamed MCP page"; }));
  ASSERT_TRUE(client->Send(ToolCall("after-rename")));
  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindDict("result"));

  ASSERT_EQ(popup, address_bar->mcp_control_popup_for_testing());
  EXPECT_TRUE(HasDescendantLabelText(popup, u"Renamed MCP page"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpControlBannerTest,
                       PreservesPopupDuringOtherWindowToolCalls) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);

  BrowserWindowInterface* other = CreateBrowser(browser()->GetProfile());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      other, embedded_test_server()->GetURL("/title2.html")));
  auto other_client = ConnectClient();
  ASSERT_TRUE(other_client);
  ASSERT_TRUE(other_client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(other_client->Read());
  ASSERT_TRUE(other_client->Send(ToolCall(
      "authorize-other", "get_page_info",
      base::DictValue().Set(
          "tab_id", GetOrCreateSidebarTabId(
                        other->tab_strip_model()->GetActiveWebContents())))));
  WaitForApprovalRequestCount(&approval, 2u);
  approval.Resolve(true);
  auto response = other_client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindDict("result"));

  browser()->GetWindow()->Activate();
  DaoAddressBarView* address_bar =
      BrowserView::GetBrowserViewForBrowser(browser())->dao_address_bar();
  ASSERT_NE(nullptr, address_bar);
  ClickButton(address_bar->mcp_control_button_for_testing());
  DaoMcpControlBannerView* popup = address_bar->mcp_control_popup_for_testing();
  ASSERT_NE(nullptr, popup);
  auto* stop_button = popup->stop_button_for_testing();
  ASSERT_TRUE(other_client->Send(ToolCall(
      "other-tool", "execute_script",
      base::DictValue().Set("code", "document.title"))));
  response = other_client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindDict("result"));
  ASSERT_EQ(popup, address_bar->mcp_control_popup_for_testing());
  EXPECT_EQ(stop_button, popup->stop_button_for_testing());
  EXPECT_TRUE(HasDescendantLabelText(
      popup, l10n_util::GetStringFUTF16(
                 IDS_DAO_MCP_CONTROL_LATEST_TOOL, u"get_page_info")));
  EXPECT_FALSE(HasDescendantLabelText(
      popup, l10n_util::GetStringFUTF16(
                 IDS_DAO_MCP_CONTROL_LATEST_TOOL, u"execute_script")));
}

IN_PROC_BROWSER_TEST_F(DaoMcpControlBannerTest,
                       ShowsIndicatorBeforeUrlPill) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser());
  ASSERT_NE(nullptr, browser_view);
  DaoAddressBarView* address_bar = browser_view->dao_address_bar();
  ASSERT_NE(nullptr, address_bar);
  views::Button* indicator = address_bar->mcp_control_button_for_testing();
  ASSERT_NE(nullptr, indicator);
  ASSERT_TRUE(indicator->GetVisible());
  browser_view->GetWidget()->GetRootView()->DeprecatedLayoutImmediately();

  EXPECT_LE(indicator->GetMirroredBounds().right(),
            address_bar->url_container_bounds().x());
  EXPECT_EQ(DaoAddressBarView::kBarHeight,
            address_bar->GetPreferredSize().height());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       MissingApprovalDelegateReleasesConnectionSlot) {
  EnableService();
  std::unique_ptr<TestMcpClient> rejected = ConnectClient();
  ASSERT_TRUE(rejected);
  ASSERT_TRUE(rejected->Send(HelloRequest(nonce())));
  ASSERT_TRUE(rejected->Read());
  ASSERT_TRUE(rejected->Send(PageApprovalCall("call-without-approval-delegate")));
  EXPECT_FALSE(rejected->Read());
  WaitUntilListeningWithoutClient();

  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce(), "replacement-hello")));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(PageApprovalCall("replacement-call")));
  WaitForApprovalRequestCount(&approval, 1u);
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ExplicitDenialReleasesConnectionSlot) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> rejected = ConnectClient();
  ASSERT_TRUE(rejected);
  ASSERT_TRUE(rejected->Send(HelloRequest(nonce())));
  ASSERT_TRUE(rejected->Read());
  std::vector<base::DictValue> pending_with_barrier;
  pending_with_barrier.push_back(PageApprovalCall("call-denied"));
  pending_with_barrier.push_back(base::DictValue()
                                     .Set("version", kDaoMcpIpcVersion)
                                     .Set("id", "denial-barrier")
                                     .Set("method", "tools/list")
                                     .Set("params", base::DictValue()));
  ASSERT_TRUE(rejected->SendBatch(std::move(pending_with_barrier)));
  std::optional<base::DictValue> barrier = rejected->Read();
  ASSERT_TRUE(barrier);
  EXPECT_EQ("denial-barrier", *barrier->FindString("id"));

  approval.Resolve(false);

  std::optional<base::DictValue> response = rejected->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("call-denied", *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("AUTHORIZATION_DENIED", *error->FindString("code"));
  WaitUntilListeningWithoutClient();

  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce(), "replacement-hello")));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(PageApprovalCall("replacement-call")));
  WaitForApprovalRequestCount(&approval, 2u);
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       StaleApprovalCannotAuthorizeReplacementConnection) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> first = ConnectClient();
  ASSERT_TRUE(first);
  ASSERT_TRUE(first->Send(HelloRequest(nonce(), "first-hello")));
  ASSERT_TRUE(first->Read());
  ASSERT_TRUE(first->Send(ToolCall(
      "first-call", "get_page_info",
      base::DictValue().Set(
          "tab_id",
          GetOrCreateSidebarTabId(
              browser()->tab_strip_model()->GetActiveWebContents())))));
  WaitForApprovalRequestCount(&approval, 1u);
  first->Disconnect();
  WaitUntilListeningWithoutClient();
  ASSERT_EQ(1u, approval.cancelled_connection_ids().size());

  std::unique_ptr<TestMcpClient> second = ConnectClient();
  ASSERT_TRUE(second);
  ASSERT_TRUE(second->Send(HelloRequest(nonce(), "second-hello")));
  ASSERT_TRUE(second->Read());
  ASSERT_TRUE(second->Send(ToolCall(
      "second-call", "get_page_info",
      base::DictValue().Set(
          "tab_id",
          GetOrCreateSidebarTabId(
              browser()->tab_strip_model()->GetActiveWebContents())))));
  WaitForApprovalRequestCount(&approval, 2u);
  ASSERT_EQ(DaoMcpStatus::kPendingApproval, service_->GetStatus().state);

  approval.ResolveAt(0, true);

  EXPECT_EQ(DaoMcpStatus::kPendingApproval, service_->GetStatus().state);
  approval.ResolveAt(1, false);
  WaitUntilListeningWithoutClient();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ApprovalTimeoutReleasesConnectionSlot) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  service_->SetTimeoutsForTesting(base::Seconds(5), base::Milliseconds(100));
  EnableService();
  std::unique_ptr<TestMcpClient> rejected = ConnectClient();
  ASSERT_TRUE(rejected);
  ASSERT_TRUE(rejected->Send(HelloRequest(nonce())));
  ASSERT_TRUE(rejected->Read());
  ASSERT_TRUE(rejected->Send(PageApprovalCall("call-timeout")));

  std::optional<base::DictValue> response = rejected->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("call-timeout", *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("AUTHORIZATION_TIMEOUT", *error->FindString("code"));
  WaitUntilListeningWithoutClient();

  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce(), "replacement-hello")));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(PageApprovalCall("replacement-call")));
  WaitForApprovalRequestCount(&approval, 2u);
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ApprovalCancelCannotReenterAsAllowed) {
  AllowDuringCancelApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  service_->SetTimeoutsForTesting(base::Seconds(5), base::Milliseconds(100));
  EnableService();
  content::WebContents* contents =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_EQ(false, content::EvalJs(
                       contents,
                       "globalThis.reentrantApprovalExecuted = false; false"));
  std::unique_ptr<TestMcpClient> rejected = ConnectClient();
  ASSERT_TRUE(rejected);
  ASSERT_TRUE(rejected->Send(HelloRequest(nonce())));
  ASSERT_TRUE(rejected->Read());
  ASSERT_TRUE(rejected->Send(ToolCall(
      "call-reentrant", "execute_script",
      base::DictValue()
          .Set("tab_id", GetOrCreateSidebarTabId(contents))
          .Set("code", "globalThis.reentrantApprovalExecuted = true; true"))));

  std::optional<base::DictValue> response = rejected->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("call-reentrant", *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("AUTHORIZATION_TIMEOUT", *error->FindString("code"));
  WaitUntilListeningWithoutClient();
  EXPECT_EQ(1u, approval.request_count());
  EXPECT_EQ(1u, approval.cancelled_request_count());
  EXPECT_FALSE(approval.has_pending_request());
  EXPECT_FALSE(service_->IsTargetControlled(contents));
  EXPECT_EQ(false,
            content::EvalJs(contents, "globalThis.reentrantApprovalExecuted"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       TargetLossDuringApprovalReleasesConnectionSlot) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> rejected = ConnectClient();
  ASSERT_TRUE(rejected);
  ASSERT_TRUE(rejected->Send(HelloRequest(nonce())));
  ASSERT_TRUE(rejected->Read());
  ASSERT_TRUE(rejected->Send(ToolCall(
      "call-target-gone", "get_page_info",
      base::DictValue().Set(
          "tab_id",
          GetOrCreateSidebarTabId(
              browser()->tab_strip_model()->GetActiveWebContents())))));
  WaitForApprovalRequestCount(&approval, 1u);
  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL("chrome://version")));

  approval.Resolve(true);

  std::optional<base::DictValue> response = rejected->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("call-target-gone", *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("TARGET_FORBIDDEN", *error->FindString("code"));
  WaitUntilListeningWithoutClient();

  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title1.html")));
  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce(), "replacement-hello")));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(PageApprovalCall("replacement-call")));
  WaitForApprovalRequestCount(&approval, 2u);
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       TerminalLeaseFailureReleasesConnectionSlot) {
  auto acquired = DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
                      ->TryAcquire({DaoToolClient::kDaoAgent,
                                    "agent-blocking-mcp", "Dao Agent"});
  ASSERT_TRUE(acquired.has_value());
  DaoAgentLease agent_lease = std::move(acquired).value();
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  service_->SetTimeoutsForTesting(base::Seconds(5), base::Milliseconds(100));
  EnableService();
  std::unique_ptr<TestMcpClient> rejected = ConnectClient();
  ASSERT_TRUE(rejected);
  ASSERT_TRUE(rejected->Send(HelloRequest(nonce())));
  ASSERT_TRUE(rejected->Read());
  ASSERT_TRUE(rejected->Send(ToolCall(
      "call-lease-timeout", "get_page_info",
      base::DictValue().Set(
          "tab_id",
          GetOrCreateSidebarTabId(
              browser()->tab_strip_model()->GetActiveWebContents())))));

  WaitForApprovalRequestCount(&approval, 1u);
  approval.Resolve(true);

  std::optional<base::DictValue> response = rejected->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("call-lease-timeout", *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("AUTHORIZATION_TIMEOUT", *error->FindString("code"));
  WaitUntilListeningWithoutClient();
  agent_lease.Reset();

  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce(), "replacement-hello")));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(PageApprovalCall("replacement-call")));
  WaitForApprovalRequestCount(&approval, 2u);
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ControlsDifferentTabsFromConcurrentConnections) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> first = ConnectClient();
  ASSERT_TRUE(first);
  ASSERT_TRUE(first->Send(HelloRequest(nonce(), "first-hello")));
  EXPECT_TRUE(first->Read());

  TabStripModel* tabs = browser()->tab_strip_model();
  content::WebContents* first_target = tabs->GetActiveWebContents();
  ASSERT_NE(nullptr, first_target);
  ASSERT_TRUE(first->Send(ToolCall(
      "first-call", "get_page_info",
      base::DictValue().Set(
          "tab_id",
          GetOrCreateSidebarTabId(
              browser()->tab_strip_model()->GetActiveWebContents())))));
  WaitForApprovalRequestCount(&approval, 1u);

  content::WebContents* second_target = chrome::AddAndReturnTabAt(
      browser(), embedded_test_server()->GetURL("/title2.html"), -1, true);
  ASSERT_NE(nullptr, second_target);
  ASSERT_TRUE(content::WaitForLoadStop(second_target));
  std::unique_ptr<TestMcpClient> second = ConnectClient();
  ASSERT_TRUE(second);
  ASSERT_TRUE(second->Send(HelloRequest(nonce(), "second-hello")));
  EXPECT_TRUE(second->Read());
  ASSERT_TRUE(second->Send(ToolCall(
      "second-call", "get_page_info",
      base::DictValue().Set(
          "tab_id",
          GetOrCreateSidebarTabId(
              browser()->tab_strip_model()->GetActiveWebContents())))));
  WaitForApprovalRequestCount(&approval, 2u);

  approval.ResolveAt(0, true);
  std::optional<base::DictValue> first_response = first->Read();
  ASSERT_TRUE(first_response);
  EXPECT_TRUE(first_response->FindDict("result"));
  approval.ResolveAt(1, true);
  std::optional<base::DictValue> second_response = second->Read();
  ASSERT_TRUE(second_response);
  EXPECT_TRUE(second_response->FindDict("result"));

  EXPECT_TRUE(service_->IsTargetControlled(first_target));
  EXPECT_TRUE(service_->IsTargetControlled(second_target));
  EXPECT_EQ(2u, service_->GetControlledTargetCount());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest, IdleHelloCandidateIsEvicted) {
  service_->SetTimeoutsForTesting(base::Milliseconds(100), base::Seconds(30));
  EnableService();
  std::unique_ptr<TestMcpClient> idle = ConnectClient();
  ASSERT_TRUE(idle);

  std::optional<base::DictValue> timeout_response = idle->Read();
  ASSERT_TRUE(timeout_response);
  const base::DictValue* error = timeout_response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("AUTHORIZATION_TIMEOUT", *error->FindString("code"));
  EXPECT_FALSE(timeout_response->FindString("id"));
  EXPECT_FALSE(idle->Read());
  WaitUntilListeningWithoutClient();

  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce(), "replacement-hello")));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(PageApprovalCall("replacement-call")));
  WaitForApprovalRequestCount(&approval, 1u);
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       EvictsLeastRecentlyActiveIdleClientAtCapacity) {
  EnableService();
  std::vector<std::unique_ptr<TestMcpClient>> clients;
  for (size_t index = 0; index < kDaoMcpMaxConnections; ++index) {
    std::unique_ptr<TestMcpClient> client = ConnectClient();
    ASSERT_TRUE(client);
    ASSERT_TRUE(client->Send(HelloRequest(nonce())));
    std::optional<base::DictValue> hello_response = client->Read();
    ASSERT_TRUE(hello_response);
    ASSERT_TRUE(hello_response->FindDict("result"));
    clients.push_back(std::move(client));
  }
  // Touch the oldest connection so the second one becomes the least recently
  // active idle candidate.
  ASSERT_TRUE(clients[0]->Send(ToolsListRequest("keep-alive")));
  ASSERT_TRUE(clients[0]->Read());

  std::unique_ptr<TestMcpClient> newcomer = ConnectClient();
  ASSERT_TRUE(newcomer);
  ASSERT_TRUE(newcomer->Send(HelloRequest(nonce(), "newcomer-hello")));
  std::optional<base::DictValue> newcomer_hello = newcomer->Read();
  ASSERT_TRUE(newcomer_hello);
  EXPECT_TRUE(newcomer_hello->FindDict("result"));
  ASSERT_TRUE(base::test::RunUntil([this] {
    return service_->connection_count_for_testing() == kDaoMcpMaxConnections;
  }));

  // If the wrong client were evicted this request would be answered instead
  // of hitting EOF, so the read cannot block forever.
  clients[1]->Send(ToolsListRequest("evicted"));
  EXPECT_FALSE(clients[1]->Read());
  ASSERT_TRUE(clients[0]->Send(ToolsListRequest("still-alive")));
  std::optional<base::DictValue> list_response = clients[0]->Read();
  ASSERT_TRUE(list_response);
  EXPECT_TRUE(list_response->FindDict("result"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       EvictsIdleApprovedClientAndReleasesLease) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> approved = ConnectClient();
  ASSERT_TRUE(approved);
  ASSERT_TRUE(approved->Send(HelloRequest(nonce())));
  ASSERT_TRUE(approved->Read());
  ASSERT_NO_FATAL_FAILURE(ApproveFirstToolCall(approved.get(), &approval));
  EXPECT_EQ(1u, service_->GetControlledTargetCount());

  // Fill the remaining slots with clients blocked on approval. Never-approved
  // idle sockets would be evicted first, so every other client must be busy
  // for the approved idle one to become the only candidate.
  std::vector<std::unique_ptr<TestMcpClient>> busy;
  for (size_t index = 1; index < kDaoMcpMaxConnections; ++index) {
    std::unique_ptr<TestMcpClient> client = ConnectClient();
    ASSERT_TRUE(client);
    ASSERT_TRUE(client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(client->Read());
    ASSERT_TRUE(client->Send(PageApprovalCall("busy-" + std::to_string(index))));
    busy.push_back(std::move(client));
  }
  ASSERT_TRUE(base::test::RunUntil([&approval] {
    return approval.request_count() == kDaoMcpMaxConnections;
  }));

  std::unique_ptr<TestMcpClient> newcomer = ConnectClient();
  ASSERT_TRUE(newcomer);
  ASSERT_TRUE(newcomer->Send(HelloRequest(nonce(), "newcomer-hello")));
  std::optional<base::DictValue> newcomer_hello = newcomer->Read();
  ASSERT_TRUE(newcomer_hello);
  EXPECT_TRUE(newcomer_hello->FindDict("result"));

  ASSERT_TRUE(base::test::RunUntil([this] {
    return service_->connection_count_for_testing() == kDaoMcpMaxConnections;
  }));
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  EXPECT_NE(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
  approved->Send(ToolsListRequest("evicted"));
  EXPECT_FALSE(approved->Read());
  ASSERT_TRUE(newcomer->Send(ToolsListRequest("admitted")));
  std::optional<base::DictValue> list_response = newcomer->Read();
  ASSERT_TRUE(list_response);
  EXPECT_TRUE(list_response->FindDict("result"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       RejectsHelloWithTooManyClientsWhenAllAreBusy) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::vector<std::unique_ptr<TestMcpClient>> clients;
  for (size_t index = 0; index < kDaoMcpMaxConnections; ++index) {
    std::unique_ptr<TestMcpClient> client = ConnectClient();
    ASSERT_TRUE(client);
    ASSERT_TRUE(client->Send(HelloRequest(nonce())));
    ASSERT_TRUE(client->Read());
    ASSERT_TRUE(client->Send(PageApprovalCall("busy-" + std::to_string(index))));
    clients.push_back(std::move(client));
  }
  ASSERT_TRUE(base::test::RunUntil([&approval] {
    return approval.request_count() == kDaoMcpMaxConnections;
  }));

  std::unique_ptr<TestMcpClient> newcomer = ConnectClient();
  ASSERT_TRUE(newcomer);
  ASSERT_TRUE(newcomer->Send(HelloRequest(nonce(), "newcomer-hello")));
  std::optional<base::DictValue> response = newcomer->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("newcomer-hello", *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("TOO_MANY_CLIENTS", *error->FindString("code"));
  EXPECT_TRUE(error->FindBool("retryable").value_or(false));
  EXPECT_FALSE(newcomer->Read());
  EXPECT_EQ(kDaoMcpMaxConnections, approval.request_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest, BoundsOutstandingToolCalls) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  std::vector<base::DictValue> calls;
  for (size_t index = 0; index < 63; ++index) {
    calls.push_back(PageApprovalCall("call-" + std::to_string(index)));
  }
  calls.push_back(base::DictValue()
                      .Set("version", kDaoMcpIpcVersion)
                      .Set("id", "pending-calls-barrier-1")
                      .Set("method", "tools/list")
                      .Set("params", base::DictValue()));
  ASSERT_TRUE(client->SendBatch(std::move(calls)));
  std::optional<base::DictValue> first_barrier = client->Read();
  ASSERT_TRUE(first_barrier);
  EXPECT_EQ("pending-calls-barrier-1", *first_barrier->FindString("id"));
  std::vector<base::DictValue> final_pending_call;
  final_pending_call.push_back(PageApprovalCall("call-63"));
  final_pending_call.push_back(base::DictValue()
                                   .Set("version", kDaoMcpIpcVersion)
                                   .Set("id", "pending-calls-barrier-2")
                                   .Set("method", "tools/list")
                                   .Set("params", base::DictValue()));
  ASSERT_TRUE(client->SendBatch(std::move(final_pending_call)));
  std::optional<base::DictValue> second_barrier = client->Read();
  ASSERT_TRUE(second_barrier);
  EXPECT_EQ("pending-calls-barrier-2", *second_barrier->FindString("id"));
  ASSERT_TRUE(client->Send(PageApprovalCall("call-64")));

  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("call-64", *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("INTERNAL_ERROR", *error->FindString("code"));
  client->Disconnect();
  WaitUntilListeningWithoutClient();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       TerminalRequestDropsLaterRequestInSameBatch) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  content::WebContents* contents =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_EQ(false,
            content::EvalJs(contents,
                            "globalThis.postTerminalExecuted = false; false"));
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);
  std::vector<base::DictValue> batch;
  batch.push_back(HelloRequest(nonce(), "duplicate-hello"));
  batch.push_back(
      ToolCall("post-terminal-call", "execute_script",
               base::DictValue().Set(
                   "code", "globalThis.postTerminalExecuted = true; true")));
  ASSERT_TRUE(client->SendBatch(std::move(batch)));

  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("duplicate-hello", *response->FindString("id"));
  const base::DictValue* error = response->FindDict("error");
  ASSERT_TRUE(error);
  EXPECT_EQ("INVALID_ARGUMENT", *error->FindString("code"));
  EXPECT_FALSE(client->Read());
  WaitUntilListeningWithoutClient();
  EXPECT_EQ(false,
            content::EvalJs(contents, "globalThis.postTerminalExecuted"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       BoundsIngressWhileUiThreadIsBlocked) {
  EnableService();
  std::unique_ptr<TestMcpClient> rejected = ConnectClient();
  ASSERT_TRUE(rejected);
  std::string flood = ExactMaximumToolsListLine("flood-1");
  flood.append(ExactMaximumToolsListLine("flood-2"));

  rejected->SendRawWhileBlockingUi(std::move(flood));

  WaitUntilListeningWithoutClient();
  EXPECT_FALSE(rejected->Read());

  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce(), "replacement-hello")));
  ASSERT_TRUE(replacement->Read());
  replacement->Disconnect();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest, SlowReaderFloodFailsClosed) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->SetReceiveBufferSize(1024));
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  std::vector<base::DictValue> requests;
  requests.reserve(1200);
  for (size_t index = 0; index < 1200; ++index) {
    requests.push_back(base::DictValue()
                           .Set("version", kDaoMcpIpcVersion)
                           .Set("id", "list-" + std::to_string(index))
                           .Set("method", "tools/list")
                           .Set("params", base::DictValue()));
  }

  client->SendBatch(std::move(requests));

  WaitUntilListeningWithoutClient();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       GracefulCloseHasDrainDeadline) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> slow_reader = ConnectClient();
  ASSERT_TRUE(slow_reader);
  ASSERT_TRUE(slow_reader->SetReceiveBufferSize(1024));
  ASSERT_TRUE(slow_reader->Send(HelloRequest(nonce())));
  ASSERT_TRUE(slow_reader->Read());
  std::vector<base::DictValue> requests;
  requests.reserve(64);
  for (size_t index = 0; index < 63; ++index) {
    const std::string index_string = std::to_string(index);
    std::string request_id(kDaoMcpMaxRequestIdBytes,
                           static_cast<char>('a' + index % 26));
    request_id.replace(0, index_string.size(), index_string);
    requests.push_back(base::DictValue()
                           .Set("version", kDaoMcpIpcVersion)
                           .Set("id", std::move(request_id))
                           .Set("method", "tools/list")
                           .Set("params", base::DictValue()));
  }
  requests.push_back(HelloRequest(nonce(), "duplicate-hello"));
  ASSERT_TRUE(slow_reader->SendBatch(std::move(requests)));

  WaitUntilListeningWithoutClient();
  slow_reader->Disconnect();
  ASSERT_TRUE(base::test::RunUntil(
      [this] { return !service_->connection_active_for_testing(); }));

  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce(), "replacement-hello")));
  ASSERT_TRUE(replacement->Read());
  replacement->Disconnect();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       DisableRemovesEndpointAndReleasesLease) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);

  service_->SetEnabled(false);

  EXPECT_EQ(DaoMcpStatus::kDisabled, service_->GetStatus().state);
  base::FilePath user_data_dir =
      base::PathService::CheckedGet(chrome::DIR_USER_DATA);
  auto layout = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      user_data_dir, base::GetCurrentProcId());
  EXPECT_TRUE(base::test::RunUntil(
      [this, layout] { return RuntimeEndpointIsAbsent(layout); }));
  auto agent_lease = DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
                         ->TryAcquire({DaoToolClient::kDaoAgent,
                                       "agent-after-disable", "Dao Agent"});
  EXPECT_TRUE(agent_lease.has_value());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       PackagedHelperCompletesRealServiceRoundTripAndEof) {
  base::ScopedAllowBlockingForTesting allow_blocking;
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();

  const base::FilePath output_dir =
      base::PathService::CheckedGet(base::DIR_EXE);
  const base::FilePath packaged_helper = output_dir.AppendASCII("Dao Debug.app")
                                             .AppendASCII("Contents")
                                             .AppendASCII("Helpers")
                                             .AppendASCII("dao-mcp");
  ASSERT_TRUE(base::PathExists(packaged_helper));
  const base::FilePath user_data_dir =
      base::PathService::CheckedGet(chrome::DIR_USER_DATA);
  PackagedHelperProcess helper;
  ASSERT_TRUE(helper.Start(packaged_helper, user_data_dir));

  ASSERT_TRUE(helper.Send(InitializeRequest("initialize-e2e")));
  std::optional<base::DictValue> initialized = helper.ReadResponse();
  ASSERT_TRUE(initialized);
  EXPECT_EQ("initialize-e2e", *initialized->FindString("id"));
  ASSERT_TRUE(initialized->FindDict("result"));
  ASSERT_TRUE(helper.Send(InitializedNotification()));
  ASSERT_TRUE(helper.Send(base::DictValue()
                              .Set("jsonrpc", "2.0")
                              .Set("id", "list-e2e")
                              .Set("method", "tools/list")
                              .Set("params", base::DictValue())));
  std::optional<base::DictValue> tools_response = helper.ReadResponse();
  ASSERT_TRUE(tools_response);
  EXPECT_EQ("list-e2e", *tools_response->FindString("id"));
  const base::ListValue* tools =
      tools_response->FindListByDottedPath("result.tools");
  ASSERT_NE(nullptr, tools);
  EXPECT_EQ(44u, tools->size());
  EXPECT_EQ(DaoMcpStatus::kListening, service_->GetStatus().state);

  ASSERT_TRUE(helper.Send(
      base::DictValue()
          .Set("jsonrpc", "2.0")
          .Set("id", "call-e2e")
          .Set("method", "tools/call")
          .Set("params",
               base::DictValue()
                   .Set("name", "get_page_info")
                   .Set("arguments",
                        base::DictValue()
                            .Set("reason",
                                 "Inspect the page for the requested task.")
                            .Set("tab_id",
                                 GetOrCreateSidebarTabId(
                                     browser()
                                         ->tab_strip_model()
                                         ->GetActiveWebContents()))))));
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.has_pending_request(); }));
  approval.Resolve(true);
  std::optional<base::DictValue> call_response = helper.ReadResponse();
  ASSERT_TRUE(call_response);
  EXPECT_EQ("call-e2e", *call_response->FindString("id"));
  const base::DictValue* call_result = call_response->FindDict("result");
  ASSERT_NE(nullptr, call_result);
  EXPECT_FALSE(call_result->FindBool("isError").value_or(true));
  const base::DictValue* structured_content =
      call_result->FindDict("structuredContent");
  ASSERT_NE(nullptr, structured_content);
  EXPECT_EQ(service_->GetAuthorizedTarget()->GetLastCommittedURL(),
            GURL(*structured_content->FindString("url")));

  helper.CloseInput();
  EXPECT_TRUE(helper.WaitForExit());
  WaitUntilListeningWithoutClient();
  EXPECT_EQ(nullptr, service_->GetAuthorizedBrowser());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
  {
    auto agent_lease =
        DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
            ->TryAcquire({DaoToolClient::kDaoAgent,
                          "agent-after-packaged-helper-eof", "Dao Agent"});
    EXPECT_TRUE(agent_lease.has_value());
  }
  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  replacement->Disconnect();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       DisconnectReleasesExternalLease) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_NO_FATAL_FAILURE(ApproveFirstToolCall(client.get(), &approval));

  base::RunLoop disconnected;
  base::CallbackListSubscription subscription =
      service_->AddObserver(base::BindRepeating(
          [](base::RunLoop* run_loop, const DaoMcpServiceStatus& status) {
            if (status.state == DaoMcpStatus::kListening) {
              run_loop->Quit();
            }
          },
          &disconnected));
  client->Disconnect();
  disconnected.Run();

  auto agent_lease = DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
                         ->TryAcquire({DaoToolClient::kDaoAgent,
                                       "agent-after-disconnect", "Dao Agent"});
  EXPECT_TRUE(agent_lease.has_value());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       WindowGrantDoesNotExposeExistingPages) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  content::WebContents* existing =
      browser()->tab_strip_model()->GetActiveWebContents();
  const std::string existing_id = GetOrCreateSidebarTabId(existing);
  ASSERT_TRUE(client->Send(ToolCall("grant-window", "list_tabs")));
  WaitForApprovalRequestCount(&approval, 1u);
  EXPECT_FALSE(approval.request().tab_target);
  approval.Resolve(true);
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(0, response->FindIntByDottedPath("result.data.count"));
  EXPECT_FALSE(service_->IsTargetControlled(existing));

  ASSERT_TRUE(
      client->Send(ToolCall("unapproved", "get_page_info",
                            base::DictValue().Set("tab_id", existing_id))));
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("error.code"));

  ASSERT_TRUE(client->Send(ToolCall(
      "research", "open_tab", base::DictValue().Set("url", "about:blank"))));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  EXPECT_EQ(existing, browser()->tab_strip_model()->GetActiveWebContents());
  EXPECT_EQ(1u, service_->GetControlledTargetCount());
  const auto connections = service_->GetConnections();
  ASSERT_EQ(1u, connections.size());
  ASSERT_EQ(1u, connections[0].tabs.size());
  service_->RevokeTab(connections[0].connection_id,
                      connections[0].tabs[0].target.tab_id);
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  EXPECT_EQ(2, browser()->tab_strip_model()->count());
  ASSERT_TRUE(client->Send(ToolCall("after-revoke", "list_tabs")));
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ(0, response->FindIntByDottedPath("result.data.count"));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       PagePickerDenialAndCancellationPreserveWindowGrant) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  content::WebContents* existing =
      browser()->tab_strip_model()->GetActiveWebContents();
  const std::string existing_id = GetOrCreateSidebarTabId(existing);

  ASSERT_TRUE(client->Send(ToolCall("pick-denied", "request_tab_access")));
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.page_request_count() == 1u; }));
  EXPECT_FALSE(approval.request().tab_target);
  approval.ResolvePageAt(0, std::nullopt);
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_FALSE(response->FindBoolByDottedPath("result.ok").value_or(true));
  EXPECT_TRUE(response->FindDictByDottedPath("result.error"));
  EXPECT_FALSE(service_->IsTargetControlled(existing));

  ASSERT_TRUE(client->Send(ToolCall("pick-cancelled", "request_tab_access")));
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.page_request_count() == 2u; }));
  ASSERT_TRUE(client->Send(CancelRequest("pick-cancelled")));
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_FALSE(response->FindBoolByDottedPath("result.ok").value_or(true));
  EXPECT_TRUE(response->FindDictByDottedPath("result.error"));
  approval.ResolvePageAt(1, existing_id);
  base::RunLoop().RunUntilIdle();
  EXPECT_FALSE(service_->IsTargetControlled(existing));
  const auto connections = service_->GetConnections();
  ASSERT_EQ(1u, connections.size());
  EXPECT_TRUE(connections[0].can_create_tabs);
  EXPECT_TRUE(connections[0].tabs.empty());

  ASSERT_TRUE(
      client->Send(ToolCall("create-after-denial", "open_tab",
                            base::DictValue().Set("url", "about:blank"))));
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  EXPECT_EQ(existing, browser()->tab_strip_model()->GetActiveWebContents());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       TabTitleTargetsUniqueBackgroundPage) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  auto* active = browser()->tab_strip_model()->GetActiveWebContents();
  auto* target = chrome::AddAndReturnTabAt(
      browser(), embedded_test_server()->GetURL("/title2.html"), -1, false);
  ASSERT_TRUE(content::WaitForLoadStop(target));
  const std::string target_id = GetOrCreateSidebarTabId(target);
  constexpr char kReason[] = "Select Title Of Awesomeness to read its text.";
  ASSERT_TRUE(client->Send(ToolCall(
      "by-title", "request_tab_access",
      base::DictValue()
          .Set("tab_title", "Title Of Awesomeness")
          .Set("reason", kReason))));
  ASSERT_NO_FATAL_FAILURE(WaitForApprovalRequestCount(&approval, 1));
  EXPECT_FALSE(approval.request().tab_target);
  approval.Resolve(true);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return approval.page_request_count() == 1; }));
  ASSERT_TRUE(approval.request().tab_target);
  EXPECT_EQ(target_id, approval.request().tab_target->tab_id);
  EXPECT_TRUE(approval.request().tab_choices.empty());
  EXPECT_EQ(kReason, approval.request().reason);
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  approval.ResolvePageAt(0, target_id);
  auto response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_EQ(target_id, *response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_EQ(active, browser()->tab_strip_model()->GetActiveWebContents());
  EXPECT_TRUE(service_->IsTargetControlled(target));
  EXPECT_FALSE(service_->IsTargetControlled(active));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       TabTitleRejectsChangedPageAndInvalidSelectors) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  auto* target = browser()->tab_strip_model()->GetActiveWebContents();
  const std::string id = GetOrCreateSidebarTabId(target);
  for (bool conflicting : {false, true}) {
    base::DictValue args;
    args.Set("tab_title", conflicting ? "Orders" : "  \t");
    if (conflicting) {
      args.Set("tab_id", id);
    }
    ASSERT_TRUE(client->Send(
        ToolCall("invalid", "request_tab_access", std::move(args))));
    auto response = client->Read();
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
    EXPECT_EQ("INVALID_ARGUMENT",
              *response->FindStringByDottedPath("error.code"));
  }
  EXPECT_EQ(0u, approval.request_count());
  ApproveWindow(client.get(), &approval);
  content::TitleWatcher orders(target, u"Orders");
  ASSERT_TRUE(content::ExecJs(target, "document.title = 'Orders'"));
  ASSERT_EQ(u"Orders", orders.WaitAndGetTitle());
  ASSERT_TRUE(client->Send(ToolCall(
      "orders", "request_tab_access",
      base::DictValue().Set("tab_title", "Orders"))));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return approval.page_request_count() == 1; }));
  ASSERT_TRUE(approval.request().tab_target);
  content::TitleWatcher changed(target, u"Another account");
  ASSERT_TRUE(content::ExecJs(target, "document.title = 'Another account'"));
  ASSERT_EQ(u"Another account", changed.WaitAndGetTitle());
  approval.ResolvePageAt(0, id);
  auto response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ("TARGET_GONE",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       TabTitleFallbackRequiresManualSelection) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  auto* target = chrome::AddAndReturnTabAt(
      browser(), embedded_test_server()->GetURL("/title2.html?first"), -1,
      false);
  ASSERT_TRUE(content::WaitForLoadStop(target));
  auto* duplicate = chrome::AddAndReturnTabAt(
      browser(), embedded_test_server()->GetURL("/title2.html?second"), -1,
      false);
  ASSERT_TRUE(content::WaitForLoadStop(duplicate));
  ASSERT_TRUE(client->Send(ToolCall(
      "duplicates", "request_tab_access",
      base::DictValue().Set("tab_title", "Title Of Awesomeness"))));
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return approval.page_request_count() == 1; }));
  EXPECT_FALSE(approval.request().tab_target);
  ASSERT_EQ(2u, approval.request().tab_choices.size());
  for (const auto& choice : approval.request().tab_choices) {
    EXPECT_EQ(u"Title Of Awesomeness", choice.title);
  }
  EXPECT_EQ(0u, service_->GetControlledTargetCount());

  // Neither enabling auto-approval mid-picker nor a new partial title may
  // silently pick the active page.
  service_->SetPageYoloModeEnabled(true);
  auto response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ("TAB_NOT_FOUND",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_FALSE(response->FindByDottedPath("result.data.tab_id"));
  ASSERT_TRUE(client->Send(ToolCall(
      "partial", "request_tab_access",
      base::DictValue().Set("tab_title", "Awesomeness"))));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ("TAB_NOT_FOUND",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ(0u, service_->GetControlledTargetCount());

  // Once the title is unique, auto-approval targets only that page.
  auto* tabs = browser()->tab_strip_model();
  tabs->DetachAndDeleteWebContentsAt(tabs->GetIndexOfWebContents(duplicate));
  ASSERT_NE(target, tabs->GetActiveWebContents());
  ASSERT_TRUE(client->Send(ToolCall(
      "unique", "request_tab_access",
      base::DictValue().Set("tab_title", "Title Of Awesomeness"))));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_EQ(GetOrCreateSidebarTabId(target),
            *response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_TRUE(service_->IsTargetControlled(target));
  EXPECT_FALSE(service_->IsTargetControlled(tabs->GetActiveWebContents()));
  EXPECT_EQ(1u, service_->GetControlledTargetCount());
  EXPECT_EQ(1u, approval.page_request_count());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       PageApprovalRejectsAmbiguousTabIds) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_NO_FATAL_FAILURE(ApproveWindow(client.get(), &approval));
  content::WebContents* first =
      browser()->tab_strip_model()->GetActiveWebContents();
  chrome::AddTabAt(browser(), GURL("about:blank"), -1, true);
  content::WebContents* second =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::WaitForLoadStop(second));
  ASSERT_EQ(GURL("about:blank"), second->GetLastCommittedURL());
  SetSidebarTabId(first, "duplicate-tab");
  SetSidebarTabId(second, "duplicate-tab");

  ASSERT_TRUE(client->Send(
      ToolCall("ambiguous-page", "request_tab_access",
               base::DictValue().Set("tab_id", "duplicate-tab"))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_FALSE(response->FindBoolByDottedPath("result.ok").value_or(true));
  ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ("INVALID_ARGUMENT",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ(0u, approval.page_request_count());
  EXPECT_FALSE(service_->IsTargetControlled(first));
  EXPECT_FALSE(service_->IsTargetControlled(second));

  // The picker exposes no IDs, so it repairs duplicates instead of failing.
  ASSERT_TRUE(client->Send(ToolCall("picker", "request_tab_access")));
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.page_request_count() == 1u; }));
  ASSERT_EQ(2u, approval.request().tab_choices.size());
  EXPECT_NE(approval.request().tab_choices[0].target.tab_id,
            approval.request().tab_choices[1].target.tab_id);
  approval.ResolvePageAt(0, std::nullopt);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_FALSE(response->FindBoolByDottedPath("result.ok").value_or(true));

  SetSidebarTabId(second, "unique-tab");
  ApprovePage(client.get(), &approval, second);
  EXPECT_FALSE(service_->IsTargetControlled(first));
  EXPECT_TRUE(service_->IsTargetControlled(second));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       PageApprovalRejectsChangedPendingIdentity) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  content::WebContents* first =
      browser()->tab_strip_model()->GetActiveWebContents();
  chrome::AddTabAt(browser(), GURL("about:blank"), -1, true);
  content::WebContents* second =
      browser()->tab_strip_model()->GetActiveWebContents();

  for (bool duplicate_id : {false, true}) {
    SCOPED_TRACE(duplicate_id);
    SetSidebarTabId(first, "selected-tab");
    SetSidebarTabId(second, "other-tab");
    const size_t expected = approval.page_request_count() + 1;
    ASSERT_TRUE(client->Send(ToolCall(
        "changed-identity", "request_tab_access",
        base::DictValue().Set("tab_id", "selected-tab"))));
    ASSERT_TRUE(base::test::RunUntil([&approval, expected] {
      return approval.page_request_count() == expected;
    }));
    SetSidebarTabId(duplicate_id ? second : first,
                    duplicate_id ? "selected-tab" : "changed-tab");
    approval.ResolvePageAt(expected - 1, "selected-tab");
    auto response = client->Read();
    ASSERT_TRUE(response);
    EXPECT_FALSE(response->FindBoolByDottedPath("result.ok").value_or(true));
    ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
    EXPECT_EQ("TARGET_GONE",
              *response->FindStringByDottedPath("result.error.code"));
    EXPECT_FALSE(service_->IsTargetControlled(first));
    EXPECT_FALSE(service_->IsTargetControlled(second));
  }
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       PageApprovalDoesNotReuseAnotherTabsGrant) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  content::WebContents* first =
      browser()->tab_strip_model()->GetActiveWebContents();
  ApprovePage(client.get(), &approval, first);
  const std::string granted_id = GetOrCreateSidebarTabId(first);
  chrome::AddTabAt(browser(), GURL("about:blank"), -1, true);
  content::WebContents* second =
      browser()->tab_strip_model()->GetActiveWebContents();
  SetSidebarTabId(first, "changed-granted-tab");
  SetSidebarTabId(second, granted_id);
  ASSERT_TRUE(client->Send(ToolCall(
      "reused-identity", "request_tab_access",
      base::DictValue().Set("tab_id", granted_id))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_FALSE(response->FindBoolByDottedPath("result.ok").value_or(true));
  EXPECT_TRUE(response->FindDictByDottedPath("result.error"));
  EXPECT_FALSE(service_->IsTargetControlled(second));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ExplicitPageApprovalRejectsChangedPendingDocument) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  content::WebContents* existing =
      browser()->tab_strip_model()->GetActiveWebContents();
  const std::string existing_id = GetOrCreateSidebarTabId(existing);
  ASSERT_TRUE(
      client->Send(ToolCall("stale-page", "request_tab_access",
                            base::DictValue().Set("tab_id", existing_id))));
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.page_request_count() == 1u; }));
  ASSERT_TRUE(content::NavigateToURL(
      existing, embedded_test_server()->GetURL("/title2.html")));
  approval.ResolvePageAt(0, existing_id);
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_FALSE(response->FindBoolByDottedPath("result.ok").value_or(true));
  EXPECT_TRUE(response->FindDictByDottedPath("result.error"));
  EXPECT_FALSE(service_->IsTargetControlled(existing));
  EXPECT_EQ(1u, service_->GetConnections().size());
}

IN_PROC_BROWSER_TEST_F(
    DaoMcpServiceBrowserTest,
    PageGrantRevokeRequiresFreshApprovalWithoutDefaultFallback) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  content::WebContents* existing =
      browser()->tab_strip_model()->GetActiveWebContents();
  const std::string existing_id = GetOrCreateSidebarTabId(existing);
  ApprovePage(client.get(), &approval, existing);
  EXPECT_EQ(existing, service_->GetAuthorizedTarget());
  const auto connections = service_->GetConnections();
  ASSERT_EQ(1u, connections.size());
  service_->RevokeTab(connections[0].connection_id, existing_id);
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
  EXPECT_EQ(existing, browser()->tab_strip_model()->GetActiveWebContents());
  ASSERT_TRUE(client->Send(ToolCall("no-default")));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindDict("error"));
  ASSERT_TRUE(
      client->Send(ToolCall("no-reacquire", "get_page_info",
                            base::DictValue().Set("tab_id", existing_id))));
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("error.code"));
  EXPECT_EQ(1u, approval.page_request_count());
  ApprovePage(client.get(), &approval, existing);
  EXPECT_EQ(existing, service_->GetAuthorizedTarget());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       FirstPageCallWithoutTabIdFailsBeforePrompting) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());

  for (const char* name : {"get_page_info", "switch_tab", "close_tab"}) {
    SCOPED_TRACE(name);
    ASSERT_TRUE(client->Send(ToolCall("no-page", name)));
    auto response = client->Read();
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
    EXPECT_EQ("AUTHORIZATION_DENIED",
              *response->FindStringByDottedPath("error.code"));
  }
  EXPECT_EQ(0u, approval.request_count());
  ApproveWindow(client.get(), &approval);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       TabIndexesCountOnlyGrantedTabs) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  TabStripModel* tabs = browser()->tab_strip_model();
  content::WebContents* existing = tabs->GetActiveWebContents();
  for (const char* id : {"open-first", "open-second"}) {
    ASSERT_TRUE(client->Send(
        ToolCall(id, "open_tab", base::DictValue().Set("url", "about:blank"))));
    auto opened = client->Read();
    ASSERT_TRUE(opened);
    ASSERT_TRUE(opened->FindBoolByDottedPath("result.ok").value_or(false));
  }
  ASSERT_EQ(3, tabs->count());

  // Newly opened tabs are listed only after their committed URL is eligible.
  for (int index = 0; index < tabs->count(); ++index) {
    ASSERT_TRUE(content::WaitForLoadStop(tabs->GetWebContentsAt(index)));
  }
  EXPECT_EQ(2u, service_->GetControlledTargetCount());
  EXPECT_FALSE(service_->IsTargetControlled(existing));

  ASSERT_TRUE(client->Send(ToolCall("list", "list_tabs")));
  auto response = client->Read();
  ASSERT_TRUE(response);
  const base::ListValue* listed =
      response->FindListByDottedPath("result.data.tabs");
  ASSERT_TRUE(listed);
  ASSERT_EQ(2u, listed->size());
  EXPECT_EQ(0, (*listed)[0].GetDict().FindInt("index"));
  EXPECT_EQ(1, (*listed)[1].GetDict().FindInt("index"));
  const std::string second_id = *(*listed)[1].GetDict().FindString("tab_id");

  // Fractional and out-of-range indices fail instead of closing the default
  // target.
  for (double index : {1.5, 2.0}) {
    SCOPED_TRACE(index);
    ASSERT_TRUE(client->Send(ToolCall(
        "bad-index", "close_tab", base::DictValue().Set("index", index))));
    response = client->Read();
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
    EXPECT_EQ("INVALID_ARGUMENT",
              *response->FindStringByDottedPath("error.code"));
    EXPECT_EQ(3, tabs->count());
  }

  ASSERT_TRUE(client->Send(
      ToolCall("close-index", "close_tab", base::DictValue().Set("index", 1))));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.data.closed_tab_id"));
  EXPECT_EQ(second_id,
            *response->FindStringByDottedPath("result.data.closed_tab_id"));
  EXPECT_EQ(1, response->FindIntByDottedPath("result.data.closed_index"));
  EXPECT_EQ(2, tabs->count());
  EXPECT_EQ(existing, tabs->GetActiveWebContents());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       RevokingOnePageKeepsAnotherPageRequestPending) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  content::WebContents* existing =
      browser()->tab_strip_model()->GetActiveWebContents();
  const std::string existing_id = GetOrCreateSidebarTabId(existing);
  ASSERT_TRUE(client->Send(ToolCall(
      "research", "open_tab", base::DictValue().Set("url", "about:blank"))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  const auto connections = service_->GetConnections();
  ASSERT_EQ(1u, connections.size());
  ASSERT_EQ(1u, connections[0].tabs.size());

  ASSERT_TRUE(
      client->Send(ToolCall("existing", "request_tab_access",
                            base::DictValue().Set("tab_id", existing_id))));
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.page_request_count() == 1u; }));
  service_->RevokeTab(connections[0].connection_id,
                      connections[0].tabs[0].target.tab_id);
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  EXPECT_TRUE(approval.cancelled_connection_ids().empty());

  approval.ResolvePageAt(0, existing_id);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  EXPECT_TRUE(service_->IsTargetControlled(existing));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       StoppingPagelessConnectionNotifiesObservers) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto first = ConnectClient();
  ASSERT_TRUE(first);
  ASSERT_TRUE(first->Send(HelloRequest(nonce(), "first-hello")));
  ASSERT_TRUE(first->Read());
  ApproveWindow(first.get(), &approval);
  // The first connection holds a lease, so it drives the summary status.
  ASSERT_TRUE(first->Send(ToolCall(
      "research", "open_tab", base::DictValue().Set("url", "about:blank"))));
  auto response = first->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));

  auto second = ConnectClient();
  ASSERT_TRUE(second);
  ASSERT_TRUE(second->Send(HelloRequest(nonce(), "second-hello")));
  ASSERT_TRUE(second->Read());
  ApproveWindow(second.get(), &approval);
  const auto connections = service_->GetConnections();
  ASSERT_EQ(2u, connections.size());
  const auto pageless =
      std::ranges::find_if(connections, [](const auto& connection) {
        return connection.tabs.empty();
      });
  ASSERT_NE(connections.end(), pageless);

  int notifications = 0;
  base::CallbackListSubscription subscription =
      service_->AddObserver(base::BindRepeating(
          [](int* count, const DaoMcpServiceStatus&) { ++*count; },
          &notifications));
  service_->StopControl(pageless->connection_id);
  EXPECT_EQ(1u, service_->GetConnections().size());
  EXPECT_GT(notifications, 0);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ExplicitTabApprovalIsLimitedToThatTab) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());

  TabStripModel* tabs = browser()->tab_strip_model();
  content::WebContents* first = tabs->GetActiveWebContents();
  const std::string first_id = GetOrCreateSidebarTabId(first);
  content::WebContents* target = chrome::AddAndReturnTabAt(
      browser(), embedded_test_server()->GetURL("/title2.html"), -1, false);
  ASSERT_TRUE(content::WaitForLoadStop(target));
  const std::string target_id = GetOrCreateSidebarTabId(target);
  BrowserWindowInterface* other_browser =
      CreateBrowser(browser()->GetProfile());
  other_browser->GetWindow()->Activate();

  ASSERT_TRUE(client->Send(ToolCall(
      "authorize-tab", "get_page_info",
      base::DictValue().Set("tab_id", target_id))));
  WaitForApprovalRequestCount(&approval, 1u);
  EXPECT_EQ(browser(), approval.browser());
  ASSERT_TRUE(approval.request().tab_target);
  EXPECT_EQ(target_id, approval.request().tab_target->tab_id);
  EXPECT_EQ(target->GetLastCommittedURL().spec(),
            approval.request().tab_target->url);
  EXPECT_EQ(target->GetTitle(), approval.request().tab_title);
  EXPECT_EQ(first, tabs->GetActiveWebContents());
  approval.Resolve(true);
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  EXPECT_EQ(target, service_->GetAuthorizedTarget());
  EXPECT_FALSE(service_->IsTargetControlled(first));

  ASSERT_TRUE(client->Send(ToolCall("list", "list_tabs")));
  response = client->Read();
  ASSERT_TRUE(response);
  const base::ListValue* listed =
      response->FindListByDottedPath("result.data.tabs");
  ASSERT_TRUE(listed);
  ASSERT_EQ(1u, listed->size());
  EXPECT_EQ(target_id, *listed->front().GetDict().FindString("tab_id"));

  for (const char* name : {"switch_tab", "close_tab"}) {
    for (bool use_index : {false, true}) {
      base::DictValue arguments;
      if (use_index) {
        // Indices count granted tabs only, so the hidden tab is unreachable.
        arguments.Set("index", 1);
      } else {
        arguments.Set("tab_id", first_id);
      }
      ASSERT_TRUE(client->Send(
          ToolCall("outside-tab", name, std::move(arguments))));
      response = client->Read();
      ASSERT_TRUE(response);
      ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
      EXPECT_EQ(use_index ? "INVALID_ARGUMENT" : "AUTHORIZATION_DENIED",
                *response->FindStringByDottedPath("error.code"));
      EXPECT_EQ(first, tabs->GetActiveWebContents());
      EXPECT_EQ(2, tabs->count());
    }
  }
  ASSERT_TRUE(client->Send(ToolCall(
      "open", "open_tab", base::DictValue().Set("url", "about:blank"))));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ(2, tabs->count());

  ASSERT_TRUE(client->Send(ToolCall(
      "other-page", "execute_script",
      base::DictValue().Set("tab_id", first_id).Set("code", "document.title"))));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("error.code"));

  ASSERT_TRUE(client->Send(ToolCall("default-page")));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.target.tab_id"));
  EXPECT_EQ(target_id, *response->FindStringByDottedPath("result.target.tab_id"));
  EXPECT_EQ(1u, approval.request_count());

  ASSERT_TRUE(client->Send(ToolCall("close-authorized", "close_tab")));
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  ASSERT_TRUE(response->FindStringByDottedPath("result.data.closed_tab_id"));
  EXPECT_EQ(target_id,
            *response->FindStringByDottedPath("result.data.closed_tab_id"));
  EXPECT_FALSE(response->FindDictByDottedPath("result.target"));
  EXPECT_EQ(1u, service_->GetConnections().size());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
  EXPECT_FALSE(service_->IsTargetControlled(first));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ExplicitListTabsLosesApprovalWithItsTarget) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  TabStripModel* tabs = browser()->tab_strip_model();
  content::WebContents* keeper = tabs->GetActiveWebContents();
  content::WebContents* target = chrome::AddAndReturnTabAt(
      browser(), embedded_test_server()->GetURL("/title2.html"), -1, false);
  ASSERT_TRUE(content::WaitForLoadStop(target));
  ASSERT_TRUE(client->Send(ToolCall(
      "list-target", "list_tabs",
      base::DictValue().Set("tab_id", GetOrCreateSidebarTabId(target)))));
  WaitForApprovalRequestCount(&approval, 1u);
  ASSERT_TRUE(approval.request().tab_target);
  tabs->DetachAndDeleteWebContentsAt(tabs->GetIndexOfWebContents(target));
  approval.Resolve(true);
  auto response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
  // The initial approval cannot grant a page that disappeared while pending.
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("error.code"));
  EXPECT_FALSE(response->FindDict("result"));
  WaitUntilListeningWithoutClient();
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
  EXPECT_FALSE(service_->IsTargetControlled(keeper));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       MissingInitialTabCanRetryWithPicker) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());

  ASSERT_TRUE(client->Send(ToolCall(
      "missing-tab", "request_tab_access",
      base::DictValue().Set("tab_id", "missing-tab"))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
  EXPECT_EQ("TAB_NOT_FOUND", *response->FindStringByDottedPath("error.code"));
  EXPECT_TRUE(response->FindBoolByDottedPath("error.retryable").value_or(false));
  EXPECT_EQ(0u, approval.request_count());
  EXPECT_EQ(0u, approval.page_request_count());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());

  ASSERT_TRUE(client->Send(ToolCall("retry-with-picker", "request_tab_access")));
  ASSERT_NO_FATAL_FAILURE(WaitForApprovalRequestCount(&approval, 1u));
  EXPECT_FALSE(approval.request().tab_target);
  approval.Resolve(true);
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.page_request_count() == 1u; }));
  EXPECT_FALSE(approval.request().tab_target);
  ASSERT_FALSE(approval.request().tab_choices.empty());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  content::WebContents* selected =
      browser()->tab_strip_model()->GetActiveWebContents();
  const std::string selected_id = GetOrCreateSidebarTabId(selected);
  approval.ResolvePageAt(0, selected_id);
  response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_TRUE(response->FindBoolByDottedPath("result.ok").value_or(false));
  ASSERT_TRUE(response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_EQ(selected_id, *response->FindStringByDottedPath("result.data.tab_id"));
  EXPECT_EQ(selected, service_->GetAuthorizedTarget());
  EXPECT_TRUE(service_->IsTargetControlled(selected));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       MissingTabRetryKeepsDenialAndForbiddenTargetsDistinct) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_NO_FATAL_FAILURE(ApproveWindow(client.get(), &approval));

  ASSERT_TRUE(client->Send(ToolCall(
      "missing-tab", "request_tab_access",
      base::DictValue().Set("tab_id", "missing-tab"))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ("TAB_NOT_FOUND",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_TRUE(
      response->FindBoolByDottedPath("result.error.retryable").value_or(false));
  EXPECT_EQ(0u, approval.page_request_count());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());

  ASSERT_TRUE(client->Send(ToolCall("retry-with-picker", "request_tab_access")));
  ASSERT_TRUE(base::test::RunUntil(
      [&approval] { return approval.page_request_count() == 1u; }));
  EXPECT_FALSE(approval.request().tab_target);
  ASSERT_FALSE(approval.request().tab_choices.empty());
  approval.ResolvePageAt(0, std::nullopt);
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_FALSE(
      response->FindBoolByDottedPath("result.error.retryable").value_or(true));
  EXPECT_EQ(1u, approval.page_request_count());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());

  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), GURL("dao://settings/")));
  const std::string forbidden_id = GetOrCreateSidebarTabId(
      browser()->tab_strip_model()->GetActiveWebContents());
  ASSERT_TRUE(client->Send(ToolCall(
      "forbidden-tab", "request_tab_access",
      base::DictValue().Set("tab_id", forbidden_id))));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("result.error.code"));
  EXPECT_EQ("AUTHORIZATION_DENIED",
            *response->FindStringByDottedPath("result.error.code"));
  EXPECT_FALSE(
      response->FindBoolByDottedPath("result.error.retryable").value_or(true));
  EXPECT_EQ(1u, approval.request_count());
  EXPECT_EQ(1u, approval.page_request_count());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       InvalidExplicitTabNeverFallsBackOrPrompts) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  base::ListValue invalid_ids;
  invalid_ids.Append("");
  invalid_ids.Append(7);
  invalid_ids.Append("missing-tab");
  for (const auto& id : invalid_ids) {
    ASSERT_TRUE(client->Send(ToolCall(
        "invalid-tab", "get_page_info",
        base::DictValue().Set("tab_id", id.Clone()))));
    auto response = client->Read();
    ASSERT_TRUE(response);
    ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
    EXPECT_EQ(id.is_string() && !id.GetString().empty() ? "TAB_NOT_FOUND"
                                                     : "INVALID_ARGUMENT",
              *response->FindStringByDottedPath("error.code"));
    EXPECT_FALSE(response->FindDict("result"));
    EXPECT_EQ(0u, approval.request_count());
    EXPECT_EQ(0u, service_->GetControlledTargetCount());
    EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
  }

  BrowserWindowInterface* other = CreateBrowser(browser()->GetProfile());
  content::WebContents* first =
      browser()->tab_strip_model()->GetActiveWebContents();
  content::WebContents* second = other->tab_strip_model()->GetActiveWebContents();
  SetSidebarTabId(first, "duplicate-tab");
  SetSidebarTabId(second, "duplicate-tab");
  ASSERT_TRUE(client->Send(ToolCall(
      "ambiguous-tab", "get_page_info",
      base::DictValue().Set("tab_id", "duplicate-tab"))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
  EXPECT_EQ("INVALID_ARGUMENT", *response->FindStringByDottedPath("error.code"));
  EXPECT_EQ(0u, approval.request_count());

  SetSidebarTabId(second, "forbidden-tab");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(other, GURL("dao://settings/")));
  ASSERT_TRUE(client->Send(ToolCall(
      "forbidden-tab", "get_page_info",
      base::DictValue().Set("tab_id", GetOrCreateSidebarTabId(second)))));
  response = client->Read();
  ASSERT_TRUE(response);
  ASSERT_TRUE(response->FindStringByDottedPath("error.code"));
  EXPECT_EQ("TARGET_FORBIDDEN", *response->FindStringByDottedPath("error.code"));
  EXPECT_EQ(0u, approval.request_count());
  EXPECT_EQ(0u, approval.page_request_count());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       RoutesEachControlledTabWithoutChangingTheActiveTab) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  ApprovePage(client.get(), &approval,
              browser()->tab_strip_model()->GetActiveWebContents());

  TabStripModel* tabs = browser()->tab_strip_model();
  content::WebContents* first = tabs->GetActiveWebContents();
  ASSERT_NE(nullptr, first);
  const std::string first_id = GetOrCreateSidebarTabId(first);
  content::WebContents* second = chrome::AddAndReturnTabAt(
      browser(), embedded_test_server()->GetURL("/title2.html"), -1, false);
  ASSERT_NE(nullptr, second);
  ASSERT_TRUE(content::WaitForLoadStop(second));
  RepairDuplicateSidebarTabIds({first, second});
  const std::string second_id = GetOrCreateSidebarTabId(second);

  ApprovePage(client.get(), &approval, second);
  ASSERT_TRUE(
      client->Send(ToolCall("switch-second", "switch_tab",
                            base::DictValue().Set("tab_id", second_id))));
  std::optional<base::DictValue> switch_response = client->Read();
  ASSERT_TRUE(switch_response);
  const base::DictValue* switch_result =
      switch_response->FindDict("result");
  ASSERT_NE(nullptr, switch_result);
  EXPECT_TRUE(switch_result->FindBool("ok").value_or(false));
  EXPECT_EQ(second, tabs->GetActiveWebContents());
  EXPECT_EQ(second, service_->GetAuthorizedTarget());
  EXPECT_EQ(2u, service_->GetControlledTargetCount());
  EXPECT_TRUE(service_->IsTargetControlled(first));
  EXPECT_TRUE(service_->IsTargetControlled(second));

  tabs->ActivateTabAt(tabs->GetIndexOfWebContents(first));
  ASSERT_EQ(first, tabs->GetActiveWebContents());
  ASSERT_TRUE(client->Send(ToolCall(
      "route-second", "execute_script",
      base::DictValue()
          .Set("tab_id", second_id)
          .Set("code", "document.body.dataset.mcpRoute = 'explicit'"))));
  std::optional<base::DictValue> explicit_response = client->Read();
  ASSERT_TRUE(explicit_response);
  const base::DictValue* explicit_result =
      explicit_response->FindDict("result");
  ASSERT_NE(nullptr, explicit_result);
  EXPECT_TRUE(explicit_result->FindBool("ok").value_or(false));
  EXPECT_EQ(first, tabs->GetActiveWebContents());
  EXPECT_EQ("absent",
            content::EvalJs(first,
                            "document.body.dataset.mcpRoute || 'absent'")
                .ExtractString());
  EXPECT_EQ("explicit",
            content::EvalJs(second, "document.body.dataset.mcpRoute")
                .ExtractString());

  ASSERT_TRUE(client->Send(ToolCall(
      "route-default", "execute_script",
      base::DictValue().Set(
          "code", "document.body.dataset.mcpDefault = 'second'"))));
  std::optional<base::DictValue> default_response = client->Read();
  ASSERT_TRUE(default_response);
  const base::DictValue* default_result =
      default_response->FindDict("result");
  ASSERT_NE(nullptr, default_result);
  EXPECT_TRUE(default_result->FindBool("ok").value_or(false));
  EXPECT_EQ(first, tabs->GetActiveWebContents());
  EXPECT_EQ("second",
            content::EvalJs(second, "document.body.dataset.mcpDefault")
                .ExtractString());

  ASSERT_TRUE(client->Send(ToolCall(
      "open-third", "open_tab",
      base::DictValue().Set(
          "url", embedded_test_server()->GetURL("/title3.html").spec()))));
  std::optional<base::DictValue> open_response = client->Read();
  ASSERT_TRUE(open_response);
  const base::DictValue* open_result = open_response->FindDict("result");
  ASSERT_NE(nullptr, open_result);
  EXPECT_TRUE(open_result->FindBool("ok").value_or(false));
  content::WebContents* third = service_->GetAuthorizedTarget();
  EXPECT_EQ(first, tabs->GetActiveWebContents());
  ASSERT_NE(nullptr, third);
  EXPECT_NE(first, third);
  EXPECT_NE(second, third);
  EXPECT_EQ(third, service_->GetAuthorizedTarget());
  EXPECT_EQ(3u, service_->GetControlledTargetCount());
  EXPECT_TRUE(service_->IsTargetControlled(first));
  EXPECT_TRUE(service_->IsTargetControlled(second));
  EXPECT_TRUE(service_->IsTargetControlled(third));

  ASSERT_TRUE(client->Send(ToolCall(
      "unknown-target", "get_page_info",
      base::DictValue().Set("tab_id", "not-controlled"))));
  std::optional<base::DictValue> unknown_response = client->Read();
  ASSERT_TRUE(unknown_response);
  const base::DictValue* unknown_error = unknown_response->FindDict("error");
  ASSERT_NE(nullptr, unknown_error);
  EXPECT_EQ("AUTHORIZATION_DENIED", *unknown_error->FindString("code"));
  EXPECT_EQ(first_id, GetSidebarTabId(first));
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       RemovingOneControlledTabPreservesTheOthers) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveWindow(client.get(), &approval);
  ApprovePage(client.get(), &approval,
              browser()->tab_strip_model()->GetActiveWebContents());

  TabStripModel* tabs = browser()->tab_strip_model();
  content::WebContents* first = tabs->GetActiveWebContents();
  ASSERT_NE(nullptr, first);
  content::WebContents* second = chrome::AddAndReturnTabAt(
      browser(), embedded_test_server()->GetURL("/title2.html"), -1, false);
  ASSERT_NE(nullptr, second);
  ASSERT_TRUE(content::WaitForLoadStop(second));
  RepairDuplicateSidebarTabIds({first, second});
  ApprovePage(client.get(), &approval, second);
  ASSERT_TRUE(client->Send(ToolCall(
      "switch-second", "switch_tab",
      base::DictValue().Set("tab_id", GetOrCreateSidebarTabId(second)))));
  ASSERT_TRUE(client->Read());
  ASSERT_EQ(2u, service_->GetControlledTargetCount());

  chrome::AddTabAt(browser(), GURL("about:blank"), -1, true);
  content::WebContents* keeper = tabs->GetActiveWebContents();
  ASSERT_NE(first, keeper);
  ASSERT_NE(second, keeper);
  tabs->DetachAndDeleteWebContentsAt(tabs->GetIndexOfWebContents(second));
  ASSERT_TRUE(base::test::RunUntil([this] {
    return service_->GetStatus().state == DaoMcpStatus::kLeaseActive &&
           service_->GetControlledTargetCount() == 1u &&
           service_->GetAuthorizedTarget() == nullptr;
  }));
  EXPECT_TRUE(service_->IsTargetControlled(first));
  EXPECT_FALSE(service_->IsTargetControlled(keeper));

  tabs->DetachAndDeleteWebContentsAt(tabs->GetIndexOfWebContents(first));
  ASSERT_TRUE(base::test::RunUntil(
      [this] { return service_->GetControlledTargetCount() == 0u; }));
  EXPECT_EQ(1u, service_->GetConnections().size());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ForbiddenNavigationRevokesOnlyThePageGrant) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);
  const GURL eligible_url = embedded_test_server()->GetURL("/title2.html");
  ASSERT_TRUE(ui_test_utils::NavigateToURL(browser(), eligible_url));
  base::RunLoop().RunUntilIdle();
  ASSERT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
  ASSERT_TRUE(
      client->Send(ToolCall("after-eligible-navigation", "get_page_info")));
  std::optional<base::DictValue> eligible_response = client->Read();
  ASSERT_TRUE(eligible_response);
  const base::DictValue* eligible_result =
      eligible_response->FindDict("result");
  ASSERT_NE(nullptr, eligible_result);
  EXPECT_TRUE(eligible_result->FindBool("ok").value_or(false));
  const base::DictValue* eligible_data = eligible_result->FindDict("data");
  ASSERT_NE(nullptr, eligible_data);
  EXPECT_EQ(eligible_url, GURL(*eligible_data->FindString("url")));

  ASSERT_TRUE(
      ui_test_utils::NavigateToURL(browser(), GURL("chrome://version/")));

  EXPECT_TRUE(g_browser_process->local_state()->GetBoolean(
      prefs::kDaoMcpServerEnabled));
  ASSERT_TRUE(base::test::RunUntil([this] {
    return service_->GetControlledTargetCount() == 0u &&
           service_->GetAuthorizedTarget() == nullptr;
  }));
  EXPECT_EQ(1u, service_->GetConnections().size());
  {
    auto agent_lease =
        DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
            ->TryAcquire({DaoToolClient::kDaoAgent,
                          "agent-after-forbidden-navigation", "Dao Agent"});
    EXPECT_TRUE(agent_lease.has_value());
  }
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      browser(), embedded_test_server()->GetURL("/title1.html")));
  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(
      replacement->Send(HelloRequest(nonce(), "replacement-after-lifecycle")));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(PageApprovalCall("replacement-call")));
  WaitForApprovalRequestCount(&approval, 2u);
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       TargetClosePreservesTheConnection) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);
  content::WebContents* authorized_target = service_->GetAuthorizedTarget();
  ASSERT_NE(nullptr, authorized_target);
  chrome::AddTabAt(browser(), GURL("about:blank"), -1, true);
  const int target_index =
      browser()->tab_strip_model()->GetIndexOfWebContents(authorized_target);
  ASSERT_NE(TabStripModel::kNoTab, target_index);

  browser()->tab_strip_model()->DetachAndDeleteWebContentsAt(target_index);

  ASSERT_TRUE(base::test::RunUntil([this] {
    return service_->GetControlledTargetCount() == 0u &&
           service_->GetAuthorizedTarget() == nullptr;
  }));
  EXPECT_EQ(1u, service_->GetConnections().size());
  auto agent_lease =
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
          ->TryAcquire({DaoToolClient::kDaoAgent, "agent-after-target-close",
                        "Dao Agent"});
  EXPECT_TRUE(agent_lease.has_value());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ClosePinnedTargetDoesNotGrantTheReplacement) {
  content::WebContents* pinned =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_NE(nullptr, pinned);
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);
  ASSERT_EQ(pinned, service_->GetAuthorizedTarget());
  chrome::AddTabAt(browser(), GURL("chrome://version/"), -1, true);
  ASSERT_NE(pinned, browser()->tab_strip_model()->GetActiveWebContents());

  ASSERT_TRUE(client->Send(ToolCall("close-to-forbidden", "close_tab")));
  std::optional<base::DictValue> response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_EQ("close-to-forbidden", *response->FindString("id"));
  const base::DictValue* result = response->FindDict("result");
  ASSERT_NE(nullptr, result);
  EXPECT_TRUE(result->FindBool("ok").value_or(false));
  EXPECT_EQ(1u, service_->GetConnections().size());
  EXPECT_EQ(0u, service_->GetControlledTargetCount());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
}

IN_PROC_BROWSER_TEST_F(
    DaoMcpServiceBrowserTest,
    DiscardReplacementWaitsForCommitThenRejectsForbiddenNavigation) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);

  auto legal_replacement = content::WebContents::Create(
      content::WebContents::CreateParams(browser()->GetProfile()));
  content::WebContents* legal_contents = legal_replacement.get();
  std::unique_ptr<content::WebContents> first_discarded =
      browser()->tab_strip_model()->DiscardWebContents(
          browser()->tab_strip_model()->GetWebContentsAt(0),
          std::move(legal_replacement));
  ASSERT_TRUE(first_discarded);
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
  EXPECT_EQ(legal_contents, service_->GetAuthorizedTarget());

  const GURL discard_url = embedded_test_server()->GetURL("/title2.html");
  ASSERT_TRUE(content::NavigateToURL(legal_contents, discard_url));
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
  EXPECT_EQ(legal_contents, service_->GetAuthorizedTarget());
  ASSERT_TRUE(client->Send(ToolCall("after-discard-commit", "get_page_info")));
  std::optional<base::DictValue> discard_response = client->Read();
  ASSERT_TRUE(discard_response);
  const base::DictValue* discard_result = discard_response->FindDict("result");
  ASSERT_NE(nullptr, discard_result);
  EXPECT_TRUE(discard_result->FindBool("ok").value_or(false));
  const base::DictValue* discard_data = discard_result->FindDict("data");
  ASSERT_NE(nullptr, discard_data);
  EXPECT_EQ(discard_url, GURL(*discard_data->FindString("url")));

  auto forbidden_replacement = content::WebContents::Create(
      content::WebContents::CreateParams(browser()->GetProfile()));
  content::WebContents* forbidden_contents = forbidden_replacement.get();
  std::unique_ptr<content::WebContents> second_discarded =
      browser()->tab_strip_model()->DiscardWebContents(
          browser()->tab_strip_model()->GetWebContentsAt(0),
          std::move(forbidden_replacement));
  ASSERT_TRUE(second_discarded);
  base::RunLoop().RunUntilIdle();
  EXPECT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
  EXPECT_EQ(forbidden_contents, service_->GetAuthorizedTarget());

  ASSERT_TRUE(content::NavigateToURL(forbidden_contents,
                                     GURL("data:text/html,forbidden")));
  ASSERT_TRUE(base::test::RunUntil(
      [this] { return service_->GetControlledTargetCount() == 0u; }));
  EXPECT_EQ(1u, service_->GetConnections().size());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       AuthorizedWindowCloseTerminatesActiveControl) {
  BrowserWindowInterface* authorized_browser =
      CreateBrowser(browser()->GetProfile());
  ASSERT_TRUE(ui_test_utils::NavigateToURL(
      authorized_browser, embedded_test_server()->GetURL("/title2.html")));
  ui_test_utils::WaitForBrowserSetLastActive(authorized_browser);
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(PageApprovalCall("authorize-window", authorized_browser)));
  WaitForApprovalRequestCount(&approval, 1u);
  ASSERT_EQ(authorized_browser, approval.browser());
  approval.Resolve(true);
  ASSERT_TRUE(client->Read());
  ASSERT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);

  CloseBrowserSynchronously(authorized_browser);

  ASSERT_TRUE(base::test::RunUntil([this] {
    return service_->GetStatus().state == DaoMcpStatus::kListening &&
           service_->GetAuthorizedBrowser() == nullptr;
  }));
  auto agent_lease =
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
          ->TryAcquire({DaoToolClient::kDaoAgent, "agent-after-window-close",
                        "Dao Agent"});
  EXPECT_TRUE(agent_lease.has_value());
}

IN_PROC_BROWSER_TEST_F(
    DaoMcpServiceBrowserTest,
    SecondaryProfileDestroyedNotificationTerminatesActiveControlAndRemovesProfileFromStorage) {
  ProfileManager* profile_manager = g_browser_process->profile_manager();
  ASSERT_NE(nullptr, profile_manager);
  const base::FilePath secondary_path =
      profile_manager->GenerateNextProfileDirectoryPath();
  Profile& secondary_profile =
      profiles::testing::CreateProfileSync(profile_manager, secondary_path);
  BrowserWindowInterface* secondary_browser = CreateBrowser(&secondary_profile);
  ASSERT_NE(nullptr, secondary_browser);
  chrome::AddTabAt(secondary_browser,
                   embedded_test_server()->GetURL("/title2.html"), -1, true);
  content::WebContents* secondary_contents =
      secondary_browser->tab_strip_model()->GetActiveWebContents();
  ASSERT_NE(nullptr, secondary_contents);
  secondary_browser->GetWindow()->Show();
  ui_test_utils::WaitForBrowserSetLastActive(secondary_browser);

  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(PageApprovalCall("authorize-secondary-profile", secondary_browser)));
  WaitForApprovalRequestCount(&approval, 1u);
  ASSERT_EQ(secondary_browser, approval.browser());
  approval.Resolve(true);
  ASSERT_TRUE(client->Read());
  ASSERT_EQ(DaoMcpStatus::kLeaseActive, service_->GetStatus().state);
  ASSERT_EQ(&secondary_profile,
            service_->GetAuthorizedTarget()->GetBrowserContext());

  secondary_profile.MaybeSendDestroyedNotification();
  EXPECT_FALSE(client->Read().has_value());
  WaitUntilListeningWithoutClient();
  EXPECT_EQ(nullptr, service_->GetAuthorizedBrowser());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());

  CloseBrowserSynchronously(secondary_browser);
  profiles::SetLastUsedProfile(secondary_path.BaseName());
  base::RunLoop deleted;
  profile_manager->GetDeleteProfileHelper().MaybeScheduleProfileForDeletion(
      secondary_path,
      base::BindOnce(
          [](base::RunLoop* run_loop, Profile*) { run_loop->Quit(); },
          &deleted),
      ProfileMetrics::DELETE_PROFILE_USER_MANAGER);
  deleted.Run();

  EXPECT_TRUE(base::test::RunUntil([profile_manager, &secondary_path] {
    return !profile_manager->GetProfileAttributesStorage()
                .GetProfileAttributesWithPath(secondary_path);
  }));
  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  replacement->Disconnect();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       StopCancelsInflightCdpExactlyOnceAndClearsAllState) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);
  content::WebContents* target = service_->GetAuthorizedTarget();
  ASSERT_NE(nullptr, target);
  ASSERT_TRUE(
      client->Send(ToolCall("highlight-before-stop", "highlight_element",
                            base::DictValue().Set("selector", "body"))));
  ASSERT_TRUE(client->Read());
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser());
  ASSERT_NE(nullptr, browser_view);
  ASSERT_NE(nullptr, browser_view->dao_agent_cursor());
  browser_view->dao_agent_cursor()->ShowAtCenter();
  service_->TrackPageCursorForTesting(target);
  EXPECT_EQ(1u, service_->page_highlight_count_for_testing());
  EXPECT_EQ(1u, service_->page_cursor_count_for_testing());
  EXPECT_TRUE(browser_view->dao_agent_cursor()->GetVisible());

  const size_t completions_before =
      service_->tool_call_completion_count_for_testing();
  int stop_callback_count = 0;
  bool stop_armed = true;
  service_->SetDevToolsCommandCallbackForTesting(base::BindRepeating(
      [](DaoMcpService* service, bool* armed, int* callback_count,
         const std::string& method) {
        if (*armed && method == "Runtime.evaluate") {
          *armed = false;
          ++*callback_count;
          service->StopControl(service->GetConnections().front().connection_id);
        }
      },
      service_.get(), &stop_armed, &stop_callback_count));
  ASSERT_TRUE(client->Send(
      ToolCall("inflight-stop", "execute_script",
               base::DictValue()
                   .Set("code", "document.body.dataset.daoMcpLateStop = 'yes'")
                   .Set("lock_tab", true))));
  std::optional<base::DictValue> cancelled = client->Read();
  ASSERT_TRUE(cancelled);
  EXPECT_EQ("inflight-stop", *cancelled->FindString("id"));
  const base::DictValue* cancelled_result = cancelled->FindDict("result");
  ASSERT_NE(nullptr, cancelled_result);
  EXPECT_FALSE(cancelled_result->FindBool("ok").value_or(true));
  const base::DictValue* cancelled_error = cancelled_result->FindDict("error");
  ASSERT_NE(nullptr, cancelled_error);
  EXPECT_EQ("TOOL_CANCELLED", *cancelled_error->FindString("code"));
  EXPECT_FALSE(client->Read().has_value());
  service_->SetDevToolsCommandCallbackForTesting({});
  WaitUntilListeningWithoutClient();

  EXPECT_EQ(1, stop_callback_count);
  EXPECT_EQ(completions_before + 1,
            service_->tool_call_completion_count_for_testing());
  EXPECT_EQ(0u, service_->active_tool_call_count_for_testing());
  EXPECT_EQ(0u, service_->pending_executor_call_count_for_testing());
  EXPECT_EQ(0u, service_->pending_devtools_command_count_for_testing());
  EXPECT_FALSE(service_->devtools_attached_for_testing());
  EXPECT_EQ(0u, service_->page_operation_count_for_testing());
  EXPECT_EQ(0u, service_->page_lock_count_for_testing());
  EXPECT_EQ(0u, service_->page_highlight_count_for_testing());
  EXPECT_EQ(0u, service_->page_cursor_count_for_testing());
  EXPECT_FALSE(DaoAgentLockTabHelper::IsLocked(target));
  EXPECT_EQ("absent",
            content::EvalJs(target,
                            "document.body.dataset.daoMcpLateStop || 'absent'")
                .ExtractString());
  EXPECT_FALSE(browser_view->dao_agent_cursor()->GetVisible());
  EXPECT_EQ(nullptr, service_->GetAuthorizedBrowser());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());
  auto agent_lease = DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
                         ->TryAcquire({DaoToolClient::kDaoAgent,
                                       "agent-after-active-stop", "Dao Agent"});
  EXPECT_TRUE(agent_lease.has_value());
  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  replacement->Disconnect();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       DisableDuringInflightCdpCompletesOnceAndClearsAllState) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);
  content::WebContents* target = service_->GetAuthorizedTarget();
  ASSERT_NE(nullptr, target);

  const size_t completions_before =
      service_->tool_call_completion_count_for_testing();
  int disable_callback_count = 0;
  bool disable_armed = true;
  service_->SetDevToolsCommandCallbackForTesting(base::BindRepeating(
      [](DaoMcpService* service, bool* armed, int* callback_count,
         const std::string& method) {
        if (*armed && method == "Runtime.evaluate") {
          *armed = false;
          ++*callback_count;
          service->SetEnabled(false);
        }
      },
      service_.get(), &disable_armed, &disable_callback_count));
  ASSERT_TRUE(client->Send(ToolCall("inflight-disable", "execute_script",
                                    base::DictValue()
                                        .Set("code",
                                             "document.body.dataset."
                                             "daoMcpLateDisable = 'yes'")
                                        .Set("lock_tab", true))));
  EXPECT_FALSE(client->Read().has_value());
  service_->SetDevToolsCommandCallbackForTesting({});

  EXPECT_EQ(1, disable_callback_count);
  EXPECT_EQ(completions_before + 1,
            service_->tool_call_completion_count_for_testing());
  EXPECT_EQ(DaoMcpStatus::kDisabled, service_->GetStatus().state);
  EXPECT_EQ(0u, service_->active_tool_call_count_for_testing());
  EXPECT_EQ(0u, service_->pending_executor_call_count_for_testing());
  EXPECT_EQ(0u, service_->pending_devtools_command_count_for_testing());
  EXPECT_FALSE(service_->devtools_attached_for_testing());
  EXPECT_EQ(0u, service_->page_operation_count_for_testing());
  EXPECT_EQ(0u, service_->page_lock_count_for_testing());
  EXPECT_EQ(0u, service_->page_highlight_count_for_testing());
  EXPECT_EQ(0u, service_->page_cursor_count_for_testing());
  EXPECT_FALSE(DaoAgentLockTabHelper::IsLocked(target));
  EXPECT_EQ("absent",
            content::EvalJs(
                target, "document.body.dataset.daoMcpLateDisable || 'absent'")
                .ExtractString());
  EXPECT_EQ(nullptr, service_->GetAuthorizedBrowser());
  EXPECT_EQ(nullptr, service_->GetAuthorizedTarget());

  base::FilePath user_data_dir =
      base::PathService::CheckedGet(chrome::DIR_USER_DATA);
  auto layout = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      user_data_dir, base::GetCurrentProcId());
  EXPECT_TRUE(base::test::RunUntil(
      [this, layout] { return RuntimeEndpointIsAbsent(layout); }));
  auto agent_lease =
      DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
          ->TryAcquire({DaoToolClient::kDaoAgent, "agent-after-active-disable",
                        "Dao Agent"});
  EXPECT_TRUE(agent_lease.has_value());

  EnableService();
  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  replacement->Disconnect();
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ScriptActionsShowCursorOnTheVisibleTarget) {
  BrowserView* view = BrowserView::GetBrowserViewForBrowser(browser());
  content::WebContents* target = view->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = `
      <style>
        button, input { position:absolute; left:40px; width:120px;
                        height:40px; box-sizing:border-box }
      </style>
      <button id="action" style="top:60px">Continue</button>
      <input id="field" style="top:180px">`;
    window.clicks = 0;
    action.onclick = () => { ++window.clicks; action.remove(); };
  )"));
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);
  ASSERT_TRUE(base::test::RunUntil(
      [&] { return CanAnimateAgentCursorForTarget(target); }));
  DaoAgentCursorView* cursor = view->dao_agent_cursor();
  ASSERT_TRUE(cursor);
  ASSERT_TRUE(client->Send(ToolCall(
      "read", "execute_script", base::DictValue().Set("code", "action.id"))));
  ASSERT_TRUE(client->Read());
  EXPECT_FALSE(cursor->is_visible());

  ASSERT_TRUE(client->Send(ToolCall(
      "click", "execute_script",
      base::DictValue().Set("code", "action.click(); window.clicks"))));
  auto click = client->Read();
  ASSERT_TRUE(click && click->FindStringByDottedPath("result.data.result"));
  EXPECT_EQ("1", *click->FindStringByDottedPath("result.data.result"));
  EXPECT_TRUE(cursor->IsDrawn());
  EXPECT_TRUE(gfx::RectF(40, 60, 120, 40)
                  .Contains(cursor->cursor_position_for_testing()));

  // Deliver the coalesced lock notification during execution, as on a slow
  // page. Its eventual unlock must not erase the new action feedback.
  service_->SetDevToolsCommandCallbackForTesting(base::BindRepeating(
      [](TabStripModel* tabs, const std::string& method) {
        if (method == "Runtime.evaluate") {
          tabs->UpdateWebContentsState(tabs->GetActiveWebContents(),
                                       TabChangeType::kAll);
        }
      },
      browser()->tab_strip_model()));
  ASSERT_TRUE(client->Send(ToolCall(
      "edit", "execute_script",
      base::DictValue().Set("lock_tab", true).Set("code", R"(
        field.value = 'Dao';
        field.dispatchEvent(new Event('input', {bubbles: true}));
        field.value
      )"))));
  auto edit = client->Read();
  ASSERT_TRUE(edit && edit->FindStringByDottedPath("result.data.result"));
  EXPECT_EQ("Dao", *edit->FindStringByDottedPath("result.data.result"));
  EXPECT_FALSE(DaoAgentLockTabHelper::IsLocked(target));
  browser()->tab_strip_model()->UpdateWebContentsState(target,
                                                       TabChangeType::kAll);
  EXPECT_TRUE(cursor->IsDrawn());
  EXPECT_TRUE(gfx::RectF(40, 180, 120, 40)
                  .Contains(cursor->cursor_position_for_testing()));
  EXPECT_FALSE(cursor->target_frame_for_testing());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       BackgroundInputPreservesForegroundCursor) {
  content::WebContents* target =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::ExecJs(target, R"(
    document.body.innerHTML = '<input id="field">';
    field.focus();
  )"));
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  auto client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ASSERT_TRUE(client->Send(PageApprovalCall("cursor-page")));
  WaitForApprovalRequestCount(&approval, 1u);
  approval.Resolve(true);
  ASSERT_TRUE(client->Read());
  chrome::AddTabAt(browser(), embedded_test_server()->GetURL("/title2.html"), 1,
                   true);
  content::WebContents* foreground =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_TRUE(content::WaitForLoadStop(foreground));
  DaoAgentCursorView* cursor =
      BrowserView::GetBrowserViewForBrowser(browser())->dao_agent_cursor();
  ASSERT_TRUE(cursor);
  cursor->ShowAtCenter();
  const gfx::PointF position = cursor->cursor_position_for_testing();
  ASSERT_TRUE(client->Send(ToolCall("background-input", "type_text",
                                    base::DictValue().Set("text", "Dao"))));
  auto response = client->Read();
  ASSERT_TRUE(response);
  EXPECT_FALSE(response->contains("error"));
  EXPECT_EQ("Dao", content::EvalJs(target, "field.value"));
  EXPECT_TRUE(cursor->is_visible());
  EXPECT_EQ(position, cursor->cursor_position_for_testing());
  EXPECT_EQ(foreground, browser()->tab_strip_model()->GetActiveWebContents());
}

IN_PROC_BROWSER_TEST_F(DaoMcpControlBannerTest,
                       StopControlAllowsAReplacementConnection) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> first = ConnectClient();
  ASSERT_TRUE(first);
  ASSERT_TRUE(first->Send(HelloRequest(nonce())));
  ASSERT_TRUE(first->Read());
  ApproveFirstToolCall(first.get(), &approval);

  const auto connections = service_->GetConnections();
  ASSERT_EQ(1u, connections.size());
  service_->StopControl(connections[0].connection_id);

  WaitUntilListeningWithoutClient();
  EXPECT_EQ(DaoMcpStatus::kListening, service_->GetStatus().state);
  EXPECT_EQ(nullptr, service_->GetAuthorizedBrowser());
  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser());
  ASSERT_NE(nullptr, browser_view);
  ASSERT_NE(nullptr, browser_view->dao_address_bar());
  EXPECT_FALSE(browser_view->dao_address_bar()
                   ->mcp_control_button_for_testing()
                   ->GetVisible());
  {
    auto agent_lease = DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
                           ->TryAcquire({DaoToolClient::kDaoAgent,
                                         "agent-after-stop", "Dao Agent"});
    EXPECT_TRUE(agent_lease.has_value());
  }

  std::unique_ptr<TestMcpClient> replacement = ConnectClient();
  ASSERT_TRUE(replacement);
  ASSERT_TRUE(replacement->Send(HelloRequest(nonce(), "replacement-hello")));
  ASSERT_TRUE(replacement->Read());
  ASSERT_TRUE(replacement->Send(PageApprovalCall("replacement-call")));
  WaitForApprovalRequestCount(&approval, 2u);
  approval.Resolve(false);
}

IN_PROC_BROWSER_TEST_F(DaoMcpControlBannerTest,
                       StopButtonCancelsInflightWorkAndReleasesLease) {
  FakeApprovalDelegate approval;
  service_->SetApprovalDelegate(&approval);
  EnableService();
  std::unique_ptr<TestMcpClient> client = ConnectClient();
  ASSERT_TRUE(client);
  ASSERT_TRUE(client->Send(HelloRequest(nonce())));
  ASSERT_TRUE(client->Read());
  ApproveFirstToolCall(client.get(), &approval);

  content::WebContents* target =
      browser()->tab_strip_model()->GetActiveWebContents();
  ASSERT_NE(nullptr, target);
  ASSERT_TRUE(client->Send(
      ToolCall("inflight-stop", "execute_script",
               base::DictValue()
                   .Set("code",
                        "(() => { const end = Date.now() + 2000; "
                        "while (Date.now() < end) {} return 'done'; })()")
                   .Set("lock_tab", true))));
  ASSERT_TRUE(base::test::RunUntil(
      [target] { return DaoAgentLockTabHelper::IsLocked(target); }));

  BrowserView* browser_view = BrowserView::GetBrowserViewForBrowser(browser());
  ASSERT_NE(nullptr, browser_view);
  DaoAddressBarView* address_bar = browser_view->dao_address_bar();
  ASSERT_NE(nullptr, address_bar);
  ASSERT_TRUE(address_bar->mcp_control_button_for_testing()->GetVisible());
  ClickButton(address_bar->mcp_control_button_for_testing());
  DaoMcpControlBannerView* popup =
      address_bar->mcp_control_popup_for_testing();
  ASSERT_NE(nullptr, popup);
  ASSERT_NE(nullptr, popup->stop_button_for_testing());
  ClickButton(popup->stop_button_for_testing());

  EXPECT_TRUE(base::test::RunUntil([this, target] {
    return service_->GetStatus().state == DaoMcpStatus::kListening &&
           !DaoAgentLockTabHelper::IsLocked(target);
  }));
  EXPECT_EQ(nullptr, address_bar->mcp_control_popup_for_testing());
  EXPECT_FALSE(address_bar->mcp_control_button_for_testing()->GetVisible());
  EXPECT_EQ(nullptr, service_->GetAuthorizedBrowser());
  auto agent_lease = DaoAgentLeaseManager::GetForProfile(browser()->GetProfile())
                         ->TryAcquire({DaoToolClient::kDaoAgent,
                                       "agent-after-stop-button", "Dao Agent"});
  EXPECT_TRUE(agent_lease.has_value());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       DisablingForgetsAlwaysAllowedSpaceClients) {
  EnableService();
  PrefService* local_state = g_browser_process->local_state();
  local_state->SetList(prefs::kDaoAgentSpaceAllowedClients,
                       base::ListValue().Append("test-client"));

  service_->SetEnabled(false);

  EXPECT_TRUE(
      local_state->GetList(prefs::kDaoAgentSpaceAllowedClients).empty());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest, ReenableRotatesNonce) {
  EnableService();
  const std::string first_nonce = nonce();
  service_->SetEnabled(false);
  EnableService();

  EXPECT_NE(first_nonce, nonce());
}

IN_PROC_BROWSER_TEST_F(DaoMcpServiceBrowserTest,
                       ShutdownRemovesEndpointAndMetadata) {
  EnableService();
  base::FilePath user_data_dir =
      base::PathService::CheckedGet(chrome::DIR_USER_DATA);
  auto layout = base::MakeRefCounted<DaoMcpRuntimeFiles>(
      user_data_dir, base::GetCurrentProcId());
  {
    base::ScopedAllowBlockingForTesting allow_blocking;
    ASSERT_TRUE(base::PathExists(layout->socket_path()));
    ASSERT_TRUE(base::PathExists(layout->metadata_path()));
  }

  service_->Shutdown();

  EXPECT_EQ(DaoMcpStatus::kDisabled, service_->GetStatus().state);
  EXPECT_TRUE(base::test::RunUntil(
      [this, layout] { return RuntimeEndpointIsAbsent(layout); }));
}

}  // namespace
}  // namespace dao
