# frozen_string_literal: true

Bundler::TestCase.describe Bundler::SelfManager do
  describe "#restart_with" do
    # When the running Ruby lives under a path containing whitespace, Gem.ruby
    # returns a quoted string. That quoting must not leak into the argv passed
    # to Kernel.exec, or the interpreter can't be found and the auto-switch to
    # the locked bundler version fails to spawn.
    it "does not embed quotes in the ruby executable when Gem.ruby is quoted" do
      # Stands in for the interpreter and shows how it was run
      fake_ruby = tmp("path with space/bin/ruby")
      create_file(fake_ruby, <<~RUBY)
        #!/usr/bin/env ruby
        puts "restarted", ARGV
      RUBY
      fake_ruby = fake_ruby.sub_ext(".bat") if Gem.win_platform?

      # Not executable, so that the command to restart needs Gem.ruby
      script = bundled_app("script.rb")
      create_file(script, <<~RUBY)
        require "bundler"
        Gem.instance_variable_set(:@ruby, #{%("#{fake_ruby}").dump})
        Bundler::SelfManager.new.send(:restart_with, Gem::Version.new("1.0.0"))
      RUBY

      sys_exec "#{Gem.ruby} #{script} install"

      expect(out).to eq("restarted\n#{script}\ninstall")
    end
  end
end
