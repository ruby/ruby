# -*- coding: us-ascii -*-
# frozen_string_literal: false
require 'test/unit'
require 'tempfile'

if Process.euid == 0
  ok = true
elsif (sudo = ENV["SUDO"]) and !sudo.empty? and (`#{sudo} echo ok` rescue false)
  ok = true
else
  ok = false
end

impl = :dtrace

# GNU/Linux distros with Systemtap support allows unprivileged users
# in the stapusr and statdev groups to work.
if RUBY_PLATFORM =~ /linux/
  impl = :stap
  begin
    require 'etc'
    ok = (%w[stapusr stapdev].map {|g|(Etc.getgrnam(g) || raise(ArgumentError)).gid} & Process.groups).size == 2
  rescue LoadError, ArgumentError
  end unless ok
end

unavailable_reason = "needs root, a working SUDO, or the stapusr and stapdev groups" unless ok

if ok
  case RUBY_PLATFORM
  when /darwin/i
    begin
      require 'pty'
    rescue LoadError
    end
  end
end

# use miniruby to reduce the amount of trace data we don't care about
miniruby = "miniruby#{RbConfig::CONFIG["EXEEXT"]}"
rubydir = File.dirname(EnvUtil.rubybin)
runner_builddir = File.dirname(rubydir)
rubybin = [rubydir, runner_builddir].map {|dir| File.join(dir, miniruby)}.find {|path| File.executable?(path)}
rubybin ||= EnvUtil.rubybin

# make sure ruby was built with --enable-dtrace and we can run
# dtrace(1) or stap(1):
cmd = "#{rubybin} --disable=gems -eexit"
case impl
when :dtrace; cmd = %W(dtrace -l -n ruby$target:::gc-sweep-end -c #{cmd})
when :stap; cmd = %W(stap -l process.mark("gc__sweep__end") -c #{cmd})
else
  warn "don't know how to check if built with #{impl} support"
  cmd = false
end

NEEDED_ENVS = [RbConfig::CONFIG["LIBPATHENV"], "RUBY", "RUBYOPT"].compact

if cmd and ok
  sudocmd = []
  if sudo
    sudocmd << sudo << "env"
    NEEDED_ENVS.each {|name| val = ENV[name] and sudocmd << "#{name}=#{val}"}
  end
  trial = [*sudocmd, *cmd]
  begin
    output = IO.popen(trial, err: [:child, :out], &:read)
    ok = $?.success?
  rescue SystemCallError => e
    output = e.message
    ok = false
  end
  unavailable_reason = "`#{trial.join(" ")}` failed:\n#{output}" unless ok
end

module DTrace
  class TestCase < Test::Unit::TestCase
    INCLUDE = File.expand_path('..', File.dirname(__FILE__))

    if RUBY_PLATFORM =~ /darwin/i
      READ_PROBES = proc do |cmd|
        lines = nil
        PTY.spawn(*cmd) do |r, w, pid|
          lines = r.readlines.each {|line| line.sub!(/\r$/, "")}
          Process.wait(pid)
        ensure
          r.close
          w.close
        end
        lines
      end if defined?(PTY)
    end

    # only handles simple cases, use a Hash for d_program
    # if there are more complex cases
    def dtrace2systemtap(d_program)
      translate = lambda do |str|
        # dtrace starts args with '0', systemtap with '1' and prefixes '$'
        str = str.gsub(/\barg(\d+)/) { "$arg#{$1.to_i + 1}" }
        # simple function mappings:
        str.gsub!(/\bcopyinstr\b/, 'user_string')
        str.gsub!(/\bstrstr\b/, 'isinstr')
        str
      end
      out = ''
      cond = nil
      d_program.split(/^/).each do |l|
        case l
        when /\bruby\$target:::([a-z-]+)/
          name = $1.gsub(/-/, '__')
          out << %Q{probe process.mark("#{name}")\n}
        when %r{/(.+)/}
          cond = translate.call($1)
        when "{\n"
          out << l
          out << "if (#{cond}) {\n" if cond
        when "}\n"
          out << "}\n" if cond
          out << l
        else
          out << translate.call(l)
        end
      end
      out
    end

    DTRACE_CMD ||= %w[dtrace]

    READ_PROBES ||= proc do |cmd|
      IO.popen(cmd, err: [:child, :out], &:readlines)
    end

    def trap_probe d_program, ruby_program, env: {}
      if Hash === d_program
        d_program = d_program[IMPL] or
          omit "#{d_program} not implemented for #{IMPL}"
      elsif String === d_program && IMPL == :stap
        d_program = dtrace2systemtap(d_program)
      end
      d = Tempfile.new(%w'probe .d')
      d.write d_program
      d.flush

      rb = Tempfile.new(%w'probed .rb')
      rb.write ruby_program
      rb.flush

      d_path  = d.path
      rb_path = rb.path
      ruby_env = env
      env_prefix = ruby_env.map {|key, val| "#{key}=#{val}" }
      cmd = [*env_prefix, "#{RUBYBIN} --disable=gems -I#{INCLUDE} #{rb_path}"].join(" ")
      if IMPL == :stap
        cmd = %W(stap #{d_path} -c #{cmd})
      else
        cmd = [*DTRACE_CMD, "-q", "-s", d_path, "-c", cmd ]
      end
      if sudo = @@sudo
        (NEEDED_ENVS + ruby_env.keys).uniq.each do |name|
          if val = ruby_env[name] || ENV[name]
            cmd.unshift("#{name}=#{val}")
          end
        end
        cmd.unshift(sudo, "env")
      end
      probes = READ_PROBES.(cmd)
      d.close(true)
      rb.close(true)
      yield(d_path, rb_path, probes)
    end
  end
end if ok

unless ENV.fetch("RUBY_TEST_DTRACE_REQUIRED", "").empty?
  module DTrace
    class TestRequired < Test::Unit::TestCase
      def test_dtrace_available
        assert(UNAVAILABLE_REASON.nil?, "RUBY_TEST_DTRACE_REQUIRED is set, but the DTrace tests can't run: #{UNAVAILABLE_REASON}")
      end
    end
  end
  DTrace::TestRequired.const_set(:UNAVAILABLE_REASON, unavailable_reason)
end

if ok
  DTrace::TestCase.class_variable_set(:@@sudo, sudo)
  DTrace::TestCase.const_set(:IMPL, impl)
  DTrace::TestCase.const_set(:RUBYBIN, rubybin)
end
