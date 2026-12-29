# frozen_string_literal: true

require_relative "setup"

require "open3"

# The output of the specs is UTF-8 even if no UTF-8 locale is set.
Encoding.default_external = Encoding::UTF_8

module Spec
  # Runs one bin/test-unit process per spec file. test-unit's parallel runner hands
  # the files to its workers and reports the result of each file.
  class ParallelRunner < Test::Unit::TestCase
    self.test_order = :defined

    RESULTS = Thread::Queue.new

    # The limit in spec/support/runner.rb starts over in the process of each file,
    # so a worker also stops after as many failures.
    MAX_FAILURES = ENV["CI"] ? 25 : Float::INFINITY

    # The problem matcher annotates the failed examples that this lists at the end.
    # test-unit would add its own annotations, but not for a failure in a hook.
    ENVIRONMENT = { "GITHUB_ACTIONS" => nil }.freeze

    class << self
      def run_files(files, options)
        define_tests(select_files(expand(files), options), options)

        success = Test::Unit::AutoRunner.run(false, nil, ["--parallel=thread"])
        report && success
      end

      def spec_process(env, *args)
        # ruby/ruby sets RUBY to run the specs with the built ruby, and starts this
        # outside of the source tree.
        Open3.capture3(env, ENV["RUBY"] || RbConfig.ruby, Path.bindir.join("test-unit").to_s, *args, chdir: Path.source_root.to_s)
      end

      def count(out)
        summary = out.scan(/\d+ tests, .*/).last.to_s
        ["test", "failure", "error", "pending", "omission"].map {|name| summary[/(\d+) #{name}/, 1].to_i }
      end

      private

      def expand(paths)
        files = paths.flat_map {|path| File.directory?(path) ? Dir[File.join(path, "**/*_spec.rb")] : path }
        files.map do |file|
          path, line = file.split(/(?=:\d+\z)/)
          path = File.exist?(path) ? File.realpath(path) : File.expand_path(path)
          "#{path}#{line}"
        end.uniq
      end

      # Starting a process only to find that every example of the file is filtered
      # out is slow, so ask for the files with matching examples first.
      def select_files(files, options)
        return files if Filters.tags.empty?

        out, _, status = spec_process({}, "--list-files", *files, *options)
        # A file fails to load. Run all of them to report which one.
        return files unless status.success?

        matching = out.lines(chomp: true)
        files.select {|file| matching.include?(file.sub(/:\d+\z/, "")) }
      end

      # The largest files go first, so that a slow one does not start last.
      def define_tests(files, options)
        files.sort_by {|file| -File.size?(file).to_i }.each do |file|
          name = file.delete_prefix("#{Path.source_root}/")
          test(name) do
            worker = Thread.current
            worker[:failures] ||= 0
            omit("Not run after #{worker[:failures]} failures") if worker[:failures] >= MAX_FAILURES

            out, err, status = self.class.spec_process(ENVIRONMENT.merge("TEST_ENV_NUMBER" => worker_id.to_s), file, *options)
            _, failures, errors = self.class.count(out.scrub!)
            worker[:failures] += failures + errors
            RESULTS << [file, out, status]

            if status.success?
              warn err unless err.empty?
            else
              raise Test::Unit::AssertionFailedError, "#{out}#{err.scrub}", []
            end
          end
        end
      end

      # The number of tests is not reliable on JRuby, where the workers update it
      # without a lock, so the result is decided by the exit statuses.
      def report
        results = Array.new(RESULTS.size) { RESULTS.pop }
        tests, failures, errors, pendings, omissions = results.map {|_, out, _| count(out) }.transpose.map(&:sum)

        if tests.to_i.zero? && results.all? {|_, _, status| status.success? }
          warn "No examples matched, so nothing was run."
          return false
        end

        failed = results.reject {|_, _, status| status.success? }
        puts "", "Failed examples:", "", failed.flat_map {|result| rerun_commands(*result) } if failed.any?
        puts "", "#{tests} examples, #{failures} failures, #{errors} errors, #{pendings} pendings, #{omissions} omissions"
        failed.empty?
      end

      def rerun_commands(file, out, status)
        commands = out.lines(chomp: true).grep(%r{\A(?:bin/test-unit|make test-bundler) .+ # })
        commands.empty? ? ["#{Path.rerun_command(file)} # #{status}"] : commands
      end
    end
  end
end
