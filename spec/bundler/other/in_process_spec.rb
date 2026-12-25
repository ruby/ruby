# frozen_string_literal: true

RSpec.describe Spec::InProcess do
  include Spec::InProcess

  def process_state
    [ENV.to_h, Dir.pwd, ARGV.dup, $stdin, $stdout, $stderr, $PROGRAM_NAME, $VERBOSE, $LOAD_PATH.dup,
     Gem::Net::HTTP, Gem.method(:bindir), Gem.paths.home, Gem.ui, Bundler.ui]
  end

  it "runs commands in the test process with the results of a subprocess" do
    gemfile "source 'https://gem.repo1'; gem 'myrack'; puts Process.pid"

    bundle "install"

    expect(last_command.command).to end_with("(in process)")
    expect(last_command).to be_success
    expect(out).to include(Process.pid.to_s, "Installing myrack 1.0.0")
    expect(the_bundle).to include_gems "myrack 1.0.0"
  end

  it "restores the process after a command fails" do
    gemfile <<-G
      ENV["LEAKED"] = "1"
      $stderr = StringIO.new
      $LOAD_PATH.unshift "leaked"
      Dir.chdir "/"
      def Gem.bindir; "/leaked"; end
      raise "broken"
    G
    state = process_state

    bundle "install", raise_on_error: false

    expect(last_command.command).to end_with("(in process)")
    expect(exitstatus).to eq(4)
    expect(process_state).to eq(state)
  end

  it "reports a command that would end the test process" do
    gemfile "exit!"

    expect { bundle "install" }.to raise_error(Spec::InProcess::ProcessEndingCall, /`exit!` was called/)
  end

  it "leaves commands that replace the process to a subprocess" do
    gemfile "source 'https://gem.repo1'"

    bundle "exec #{Gem.ruby} -e 'puts Process.pid'"

    expect(last_command.command).not_to end_with("(in process)")
    expect(out).not_to eq(Process.pid.to_s)
  end
end
