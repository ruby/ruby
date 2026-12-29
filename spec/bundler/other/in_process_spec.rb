# frozen_string_literal: true

require "rubygems/vendored_net_http"

Bundler::TestCase.describe Spec::InProcess do
  before do
    skip "commands always run in a subprocess with another RubyGems" if ENV["BUNDLER_SPEC_SYSTEM_RUBYGEMS_VERSION"]
  end

  def process_state
    [ENV.to_h, Dir.pwd, ARGV.dup, $stdin, $stdout, $stderr, $PROGRAM_NAME, $VERBOSE, $LOAD_PATH.dup,
     Gem::Net::HTTP, Gem.method(:bindir), Bundler.method(:home), Gem.paths.home, Gem.ui, Bundler.ui]
  end

  it "runs commands in the test process with the results of a subprocess" do
    gemfile "source 'https://gem.repo1'; gem 'myrack'; puts Process.pid"

    bundle "install"

    expect(last_command.command).to end_with("(in process)")
    expect(last_command).to be_success
    expect(out).to include(Process.pid.to_s, "Installing myrack 1.0.0")
    expect(the_bundle).to include_gems "myrack 1.0.0"
  end

  it "uses the gemspec of the installed Bundler" do
    gemfile "puts Gem.loaded_specs['bundler'].cache_file"

    bundle "install"

    expect(last_command.command).to end_with("(in process)")
    expect(out).to include(system_gem_path("cache", "bundler-#{Bundler::VERSION}.gem").to_s)
  end

  it "restores the process after a command fails" do
    gemfile <<-G
      ENV["LEAKED"] = "1"
      $stderr = StringIO.new
      $LOAD_PATH.unshift "leaked"
      Dir.chdir "/"
      def Gem.bindir; "/leaked"; end
      def Bundler.home; "/leaked"; end
      raise "broken"
    G
    state = process_state

    bundle "install", raise_on_error: false

    expect(last_command.command).to end_with("(in process)")
    expect(exitstatus).to eq(4)
    expect(process_state).to eq(state)
  end

  it "forgets what a Gemfile changes in the fake server" do
    gemfile "puts Gem::Net::HTTP.method_defined?(:leaked); class Gem::Net::HTTP; def leaked; end; end"

    2.times do
      bundle "install", artifice: "fail"

      expect(last_command.command).to end_with("(in process)")
      expect(out).to start_with("false")
    end
  end

  it "reports an error that Bundler does not handle like Ruby does" do
    gemfile "def Bundler.ui = raise('unhandled'); raise 'broken'"

    bundle "install", raise_on_error: false

    expect(last_command.command).to end_with("(in process)")
    expect(exitstatus).to eq(1)
    expect(err).to include("unhandled (RuntimeError)")
  end

  it "stops the threads that a failed command leaves" do
    gemfile "Thread.new { sleep }.name = 'left over'; raise 'broken'"

    bundle "install", raise_on_error: false

    expect(last_command.command).to end_with("(in process)")
    expect(err).to include("broken")
    expect(Thread.list.map(&:name)).not_to include("left over")
  end

  it "uses a subprocess for another locale, a man page or a stub" do
    gemfile "source 'https://gem.repo1'"

    bundle "install", env: { "LC_ALL" => "C" }
    expect(last_command.command).not_to end_with("(in process)")

    with_path_as("") { bundle "install --help" }
    expect(last_command.command).not_to end_with("(in process)")

    stub!(Bundler, :root)
    bundle "install"
    expect(last_command.command).not_to end_with("(in process)")
  end

  it "reports a command that would end the test process" do
    gemfile "exit!"

    expect { bundle "install" }.to raise_error(Spec::InProcess::ProcessEndingCall, /`exit!` was called/)
  end

  it "reports a command that exceeds its timeout" do
    gemfile "sleep 0.5"

    expect do
      sys_exec("#{Gem.ruby} #{installed_bindir.join("bundle")} install", env: build_env, dir: bundled_app, timeout: 0.2)
    end.to raise_error(RuntimeError, /was aborted after 0.2 seconds/)
  end

  it "leaves an interrupt to the handler of the test process" do
    skip "Process.kill does not call the handler on Windows" if Gem.win_platform?

    gemfile "Process.kill(:INT, Process.pid); sleep 0.1"
    interrupted = false
    handler = trap("INT") { interrupted = true }

    begin
      bundle "install"
    ensure
      trap("INT", handler)
    end

    expect(interrupted).to be true
  end

  it "leaves commands that replace the process to a subprocess" do
    gemfile "source 'https://gem.repo1'"

    bundle "exec #{Gem.ruby} -e 'puts Process.pid'"

    expect(last_command.command).not_to end_with("(in process)")
    expect(out).not_to eq(Process.pid.to_s)
  end
end
