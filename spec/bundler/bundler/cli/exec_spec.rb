# frozen_string_literal: true

require "bundler/cli"
require "bundler/cli/exec"

Bundler::TestCase.describe Bundler::CLI::Exec do
  subject(:command) { described_class.new(options, ["script"]) }

  let(:options) { Struct.new(:keep_file_descriptors?).new(false) }

  before do
    stub!(Bundler.current_ruby, :jruby?, false)
    ENV["BUNDLE_GEMFILE"] = bundled_app_gemfile.to_s
    Bundler.settings.temporary(disable_exec_load: true)
  end

  def expect_exec_path(path, expected_path)
    names = stub!(Bundler, :which, path)
    commands = stub!(command, :kernel_exec)
    command.run
    expect(names).to eq([["script"]])
    expect(commands).to match([[[expected_path, expected_path], a_kind_of(Hash)]])
  end

  it "preserves explicit relative paths using the primary path separator" do
    path = ".#{File::SEPARATOR}script"
    expect_exec_path(path, path)
  end

  it "preserves parent-relative paths using the primary path separator" do
    path = "..#{File::SEPARATOR}script"
    expect_exec_path(path, path)
  end

  it "preserves explicit relative paths using the alternative path separator" do
    stub_const("File::ALT_SEPARATOR", "\\")

    expect_exec_path(".\\script", ".\\script")
  end

  it "preserves parent-relative paths using the alternative path separator" do
    stub_const("File::ALT_SEPARATOR", "\\")

    expect_exec_path("..\\script", "..\\script")
  end

  it "prepends the primary path separator to other relative paths" do
    expect_exec_path(".script", ".#{File::SEPARATOR}.script")
  end

  it "treats a backslash as part of a filename when it is not a path separator" do
    stub_const("File::ALT_SEPARATOR", nil)

    expect_exec_path(".\\script", ".#{File::SEPARATOR}.\\script")
  end
end
