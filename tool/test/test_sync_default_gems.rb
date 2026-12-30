#!/usr/bin/ruby
require 'test/unit'
require 'stringio'
require 'tmpdir'
require 'rubygems/version'
require_relative '../sync_default_gems'

module Test_SyncDefaultGems
  module CaptureProcessOutput
    def capture_process_output_to(outputs)
      return yield unless outputs&.empty? == false
      IO.pipe do |r, w|
        orig = outputs.map {|out| out.dup}
        outputs.each {|out| out.reopen(w)}
        w.close
        reader = Thread.start {r.read}
        yield
      ensure
        outputs.each {|out| o = orig.shift; out.reopen(o); o.close}
        return reader.value
      end
    end
  end

  class TestMessageFilter < Test::Unit::TestCase
    def assert_message_filter(expected, trailers, input, repo = "ruby/test", sha = "0123456789")
      subject, *expected = expected
      expected.reject!(&:empty?)
      expected = [
        "[#{repo}] #{subject}\n",
        *("\n" unless expected.empty?),
        *expected.map {_1+"\n"},
        "\n",
        *trailers&.map {_1+"\n"},
        "Upstream-commit: https://github.com/#{repo}/commit/#{sha[0, 10]}\n",
      ]

      out = SyncDefaultGems.message_filter(repo, sha, input)
      assert_pattern_list(expected, out)
    end

    def test_subject_only
      expected = [
        "initial commit",
      ]
      assert_message_filter(expected, nil, "initial commit")
    end

    def test_link_in_parenthesis
      expected = [
        "fix (https://github.com/ruby/test/pull/1)",
      ]
      assert_message_filter(expected, nil, "fix (#1)")
    end

    def test_co_authored_by
      expected = [
        "commit something",
      ]
      trailers = [
        "Co-Authored-By: git <git@ruby-lang.org>",
      ]
      assert_message_filter(expected, trailers, [expected, "", trailers, ""].join("\n"))
    end

    def test_multiple_co_authored_by
      expected = [
        "many commits",
      ]
      trailers = [
        "Co-authored-by: git <git@ruby-lang.org>",
        "Co-authored-by: svn <svn@ruby-lang.org>",
      ]
      assert_message_filter(expected, trailers, [expected, "", trailers, ""].join("\n"))
    end

    def test_other_trailers
      expected = [
        "commit something",
      ]
      trailers = [
        "Reported-by: nobody",
        "Signed-off-by: svn <svn@ruby-lang.org>",
        "Reviewed-by: reviewer <reviewer@ruby-lang.org>",
        "Refs: #1",
        "Fixes: [Bug #0]",
        "Co-Authored-By: git <git@ruby-lang.org>",
      ]
      assert_message_filter(expected, trailers, [expected, "", trailers, ""].join("\n"))
    end

    def test_co_authored_by_no_newline
      expected = [
        "commit something",
      ]
      trailers = [
        "Co-Authored-By: git <git@ruby-lang.org>",
      ]
      assert_message_filter(expected, trailers, [expected, "", trailers].join("\n"))
    end

    def test_dot_ending_subject
      expected = [
        "subject with a dot.",
        "",
        "- next body line",
      ]
      assert_message_filter(expected, nil, [expected[0], expected[2], ""].join("\n"))
    end

    def test_multiline_subject
      expected = [
        "folded subject lines",
      ]
      assert_message_filter(expected, nil, "folded subject\n  lines")
    end
  end

  class TestSyncWithCommits < Test::Unit::TestCase
    include CaptureProcessOutput

    def setup
      super
      @target = nil
      pend "No git" unless system("git --version", out: IO::NULL)
      @testdir = Dir.mktmpdir("sync")
      user, email = "Ruby", "test@ruby-lang.org"
      @git_config = %W"HOME USER GIT_CONFIG_GLOBAL GNUPGHOME".each_with_object({}) {|k, c| c[k] = ENV[k]}
      ENV["HOME"] = @testdir
      ENV["USER"] = user
      ENV["GNUPGHOME"] = @testdir + '/.gnupg'
      expire = EnvUtil.apply_timeout_scale(3600).to_i
      # Generate a new unprotected key with default parameters that
      # expires after an hour.  It has to outlive the slowest test, or
      # signing a commit fails partway through it.
      if @gpgsign = system(*%w"gpg --quiet --batch --passphrase", "",
                           "--quick-generate-key", email, *%W"default default seconds=#{expire}",
                           err: IO::NULL)
        # Fetch the generated public key.
        signingkey = IO.popen(%W"gpg --quiet --list-public-key #{email}", &:read)[/^pub .*\n +\K\h+/]
      end
      ENV["GIT_CONFIG_GLOBAL"] = @testdir + "/gitconfig"
      git(*%W"config --global user.email", email)
      git(*%W"config --global user.name", user)
      git(*%W"config --global init.defaultBranch default")
      if signingkey
        git(*%W"config --global user.signingkey", signingkey)
        git(*%W"config --global commit.gpgsign true")
        git(*%W"config --global gpg.program gpg")
        git(*%W"config --global log.showSignature true")
      end
      @target = "sync-test"
      SyncDefaultGems::REPOSITORIES[@target] = SyncDefaultGems.repo(
        ["ruby/#{@target}", "default"],
        [
          ["lib", "lib"],
          ["test", "test"],
        ],
        exclude: [
          "test/fixtures/*",
        ],
      )
      @sha = {}
      @origdir = Dir.pwd
      Dir.chdir(@testdir)
      ["src", @target].each do |dir|
        git(*%W"init -q #{dir}")
        File.write("#{dir}/.gitignore", "*~\n")
        Dir.mkdir("#{dir}/lib")
        File.write("#{dir}/lib/common.rb", ":ok\n")
        Dir.mkdir("#{dir}/.github")
        Dir.mkdir("#{dir}/.github/workflows")
        File.write("#{dir}/.github/workflows/default.yml", "default:\n")
        git(*%W"add .gitignore lib/common.rb .github", chdir: dir)
        git(*%W"commit -q -m", "Initialize", chdir: dir)
        if dir == "src"
          File.write("#{dir}/lib/fine.rb", "return\n")
          Dir.mkdir("#{dir}/test")
          File.write("#{dir}/test/test_fine.rb", "return\n")
          git(*%W"add lib/fine.rb test/test_fine.rb", chdir: dir)
          git(*%W"commit -q -m", "Looks fine", chdir: dir)
        end
        Dir.mkdir("#{dir}/tool")
        File.write("#{dir}/tool/ok", "#!/bin/sh\n""echo ok\n")
        git(*%W"add tool/ok", chdir: dir)
        git(*%W"commit -q -m", "Add tool #{dir}", chdir: dir)
        @sha[dir] = top_commit(dir)
      end
      git(*%W"remote add #{@target} ../#{@target}", chdir: "src")
    end

    def teardown
      if @target
        if @gpgsign
          system(*%W"gpgconf --kill all")
        end
        Dir.chdir(@origdir)
        SyncDefaultGems::REPOSITORIES.delete(@target)
        ENV.update(@git_config)
        FileUtils.rm_rf(@testdir)
      end
      super
    end

    def capture_process_outputs
      out = err = nil
      synchronize do
        out = capture_process_output_to(STDOUT) do
          err = capture_process_output_to(STDERR) do
            yield
          end
        end
      end
      return out, err
    end

    def git(*commands, **opts)
      system("git", *commands, exception: true, **opts)
    end

    def top_commit(dir, format: "%H")
      IO.popen(%W[git log --no-show-signature --format=#{format} -1], chdir: dir, &:read)&.chomp
    end

    def assert_sync(commits = true, success: true, editor: nil)
      result = nil
      out = capture_process_output_to([STDOUT, STDERR]) do
        Dir.chdir("src") do
          orig_editor = ENV["GIT_EDITOR"]
          ENV["GIT_EDITOR"] = editor || 'false'
          edit = true if editor

          result = SyncDefaultGems.sync_default_gems_with_commits(@target, commits, edit: edit)
        ensure
          ENV["GIT_EDITOR"] = orig_editor
        end
      end
      assert_equal(success, result, out)
      out
    end

    def test_sync
      File.write("#@target/lib/common.rb", "# OK!\n")
      git(*%W"commit -q -m", "OK", "lib/common.rb", chdir: @target)
      out = assert_sync()
      assert_not_equal(@sha["src"], top_commit("src"), out)
      assert_equal("# OK!\n", File.read("src/lib/common.rb"))
      log = top_commit("src", format: "%B").lines
      assert_equal("[ruby/#@target] OK\n", log.first, out)
      assert_match(%r[Upstream-commit: https://github.com/ruby/#{@target}/commit/\h+$], log.last, out)
      assert_operator(top_commit(@target), :start_with?, log.last[/\h+$/], out)
    end

    def test_minimize_dependencies
      SyncDefaultGems::REPOSITORIES[@target].mappings <<
        ["ext/example", "ext/example"]
      Dir.mkdir("#@target/ext")
      Dir.mkdir("#@target/ext/example")
      File.write("#@target/ext/example/example.c", <<~C)
        #include "example.h"
      C
      File.write("#@target/ext/example/example.h", "")
      File.write("#@target/ext/example/depend", <<~MAKE)
        # AUTOGENERATED DEPENDENCIES START
        example.o: example.c
        example.o: example.h
        # AUTOGENERATED DEPENDENCIES END
      MAKE
      git(*%W"add ext/example", chdir: @target)
      git(*%W"commit -q -m", "Add extension", chdir: @target)

      out = assert_sync()

      assert_equal(<<~MAKE, File.read("src/ext/example/depend"), out)
        # AUTOGENERATED DEPENDENCIES START
        example.o: example.c
        # AUTOGENERATED DEPENDENCIES END
      MAKE
    end

    def test_mark_as_prerelease
      File.write("src/lib/common.rb", %[VERSION = "1.2.3"\n])
      Dir.chdir("src") do
        assert_equal("1.2.3.dev", SyncDefaultGems.mark_as_prerelease(@target, Gem::Version.new("1.2.3")))
      end
      assert_equal(%[VERSION = "1.2.3.dev"\n], File.read("src/lib/common.rb"))
    end

    def test_mark_as_prerelease_undefined
      out = capture_process_output_to([STDOUT]) do
        Dir.chdir("src") do
          assert_nil(SyncDefaultGems.mark_as_prerelease(@target, Gem::Version.new("1.2.3")))
        end
      end
      assert_match(/Cannot tell where/, out)
    end

    def test_unknown_repository
      assert_raise_with_message(RuntimeError, /unknown/) do
        SyncDefaultGems::REPOSITORIES["not-exist"]
      end
    end

    def test_skip_tool
      git(*%W"rm -q tool/ok", chdir: @target)
      git(*%W"commit -q -m", "Remove tool", chdir: @target)
      out = assert_sync()
      assert_equal(@sha["src"], top_commit("src"), out)
    end

    def test_skip_test_fixtures
      Dir.mkdir("#@target/test")
      Dir.mkdir("#@target/test/fixtures")
      File.write("#@target/test/fixtures/fixme.rb", "")
      git(*%W"add test/fixtures/fixme.rb", chdir: @target)
      git(*%W"commit -q -m", "Add fixtures", chdir: @target)
      out = assert_sync(["#{@sha[@target]}..#{@target}/default"])
      assert_equal(@sha["src"], top_commit("src"), out)
    end

    def test_skip_toplevel
      Dir.mkdir("#@target/docs")
      File.write("#@target/docs/NEWS.md", "= NEWS!!!\n")
      git(*%W"add --", "docs/NEWS.md", chdir: @target)
      File.write("#@target/docs/hello.md", "Hello\n")
      git(*%W"add --", "docs/hello.md", chdir: @target)
      git(*%W"commit -q -m", "It's a news", chdir: @target)
      out = assert_sync()
      assert_equal(@sha["src"], top_commit("src"), out)
    end

    def test_adding_toplevel
      Dir.mkdir("#@target/docs")
      File.write("#@target/docs/NEWS.md", "= New library\n")
      File.write("#@target/lib/news.rb", "return\n")
      git(*%W"add --", "docs/NEWS.md", "lib/news.rb", chdir: @target)
      git(*%W"commit -q -m", "New lib", chdir: @target)
      out = assert_sync()
      assert_not_equal(@sha["src"], top_commit("src"), out)
      assert_equal "return\n", File.read("src/lib/news.rb")
      assert_include top_commit("src", format: "oneline"), "[ruby/#{@target}] New lib"
      assert_not_operator File, :exist?, "src/docs"
    end

    def test_gitignore
      File.write("#@target/.gitignore", "*.bak\n", mode: "a")
      File.write("#@target/lib/common.rb", "Should.be_merged\n", mode: "a")
      File.write("#@target/.github/workflows/main.yml", "# Should not merge\n", mode: "a")
      git(*%W"add .github", chdir: @target)
      git(*%W"commit -q -m", "Should be common.rb only",
          *%W".gitignore lib/common.rb .github", chdir: @target)
      out = assert_sync()
      assert_not_equal(@sha["src"], top_commit("src"), out)
      assert_equal("*~\n", File.read("src/.gitignore"), out)
      assert_equal("#!/bin/sh\n""echo ok\n", File.read("src/tool/ok"), out)
      assert_equal(":ok\n""Should.be_merged\n", File.read("src/lib/common.rb"), out)
      assert_not_operator(File, :exist?, "src/.github/workflows/main.yml", out)
    end

    def test_gitignore_after_conflict
      File.write("src/Gemfile", "# main\n")
      git(*%W"add Gemfile", chdir: "src")
      git(*%W"commit -q -m", "Add Gemfile", chdir: "src")
      File.write("#@target/Gemfile", "# conflict\n", mode: "a")
      File.write("#@target/lib/common.rb", "Should.be_merged\n", mode: "a")
      File.write("#@target/.github/workflows/main.yml", "# Should not merge\n", mode: "a")
      git(*%W"add Gemfile .github lib/common.rb", chdir: @target)
      git(*%W"commit -q -m", "Should be common.rb only", chdir: @target)
      out = assert_sync()
      assert_not_equal(@sha["src"], top_commit("src"), out)
      assert_equal("# main\n", File.read("src/Gemfile"), out)
      assert_equal(":ok\n""Should.be_merged\n", File.read("src/lib/common.rb"), out)
      assert_not_operator(File, :exist?, "src/.github/workflows/main.yml", out)
    end

    def test_delete_after_conflict
      File.write("#@target/lib/bad.rb", "raise\n")
      git(*%W"add lib/bad.rb", chdir: @target)
      git(*%W"commit -q -m", "Add bad.rb", chdir: @target)
      out = assert_sync
      assert_equal("raise\n", File.read("src/lib/bad.rb"))

      git(*%W"rm lib/bad.rb", chdir: "src", out: IO::NULL)
      git(*%W"commit -q -m", "Remove bad.rb", chdir: "src")

      File.write("#@target/lib/bad.rb", "raise 'bar'\n")
      File.write("#@target/lib/common.rb", "Should.be_merged\n", mode: "a")
      git(*%W"add lib/bad.rb lib/common.rb", chdir: @target)
      git(*%W"commit -q -m", "Add conflict", chdir: @target)

      head = top_commit("src")
      out = assert_sync(editor: "git rm -f lib/bad.rb")
      assert_not_equal(head, top_commit("src"))
      assert_equal(":ok\n""Should.be_merged\n", File.read("src/lib/common.rb"), out)
      assert_not_operator(File, :exist?, "src/lib/bad.rb", out)
    end

    def test_squash_merge
      # This test is known to fail with git 2.43.0, which is used by Ubuntu 24.04.
      # We don't know which exact version fixed it, but we know git 2.52.0 works.
      stdout, status = Open3.capture2('git', '--version', err: File::NULL)
      omit 'git version check failed' unless status.success?
      git_version = stdout[/\Agit version \K\S+/]
      omit "git #{git_version} is too old" if Gem::Version.new(git_version) < Gem::Version.new('2.44.0')

      #   2---.   <- branch
      #  /     \
      # 1---3---3'<- merge commit with conflict resolution
      File.write("#@target/lib/conflict.rb", "# 1\n")
      git(*%W"add lib/conflict.rb", chdir: @target)
      git(*%W"commit -q -m", "Add conflict.rb", chdir: @target)

      git(*%W"checkout -q -b branch", chdir: @target)
      File.write("#@target/lib/conflict.rb", "# 2\n")
      File.write("#@target/lib/new.rb", "# new\n")
      git(*%W"add lib/conflict.rb lib/new.rb", chdir: @target)
      git(*%W"commit -q -m", "Commit in branch", chdir: @target)

      git(*%W"checkout -q default", chdir: @target)
      File.write("#@target/lib/conflict.rb", "# 3\n")
      git(*%W"add lib/conflict.rb", chdir: @target)
      git(*%W"commit -q -m", "Commit in default", chdir: @target)

      # How can I suppress "Auto-merging ..." message from git merge?
      git(*%W"merge -X ours -m", "Merge commit", "branch", chdir: @target, out: IO::NULL)

      out = assert_sync()
      assert_equal("# 3\n", File.read("src/lib/conflict.rb"), out)
      subject, body = top_commit("src", format: "%B").split("\n\n", 2)
      assert_equal("[ruby/#@target] Merge commit", subject, out)
      assert_include(body, "Commit in branch", out)
    end

    def test_sync_all_after_commit_with_multiple_co_authors
      trailers = <<~LOG
        Co-Authored-By: one <one@example.com>
        Co-Authored-By: two <two@example.com>
      LOG

      File.write("#@target/lib/common.rb", "# First change\n", mode: "a")
      git(*%W"add lib/common.rb", chdir: @target)
      git(*%W"commit -q -m", "First change", "-m", trailers, chdir: @target)

      out = assert_sync()
      log = top_commit("src", format: "%B")
      assert_include(log, trailers, out)

      File.write("#@target/lib/common.rb", "# Next change\n", mode: "a")
      git(*%W"add lib/common.rb", chdir: @target)
      git(*%W"commit -q -m", "Next change", chdir: @target)

      out = assert_sync(true)
      assert_include(File.read("src/lib/common.rb"), "# Next change\n", out)
    end

    def test_sync_all_after_commit_without_upstream_trailer
      File.write("#@target/lib/common.rb", "# First change\n", mode: "a")
      git(*%W"commit -q -m", "First change", "lib/common.rb", chdir: @target)
      synced = top_commit(@target)

      File.write("src/lib/common.rb", "# First change\n", mode: "a")
      git(*%W"commit -q -m", <<~LOG, "lib/common.rb", chdir: "src")
        [ruby/#@target] First change

        https://github.com/ruby/#@target/commit/#{synced[0, 10]}

        Co-Authored-By: one <one@example.com>
        Co-Authored-By: two <two@example.com>
      LOG

      File.write("#@target/lib/common.rb", "# Next change\n", mode: "a")
      git(*%W"commit -q -m", "Next change", "lib/common.rb", chdir: @target)

      out = assert_sync(true)
      assert_include(out, "Looking for commits in range #{synced[0, 10]}..")
      assert_equal(":ok\n# First change\n# Next change\n", File.read("src/lib/common.rb"), out)
    end

    def test_no_upstream_file
      group = SyncDefaultGems::Repository.group(%w[
          lib/un.rb
          lib/unicode_normalize/normalize.rb
          lib/unicode_normalize/tables.rb
          lib/net/https.rb
      ])
      expected = {
        "ruby/un" => %w[lib/un.rb],
        "ruby/net-http" => %w[lib/net/https.rb],
        nil => %w[lib/unicode_normalize/normalize.rb lib/unicode_normalize/tables.rb],
      }
      assert_equal(expected, group)
    end
  end if /darwin|linux/ =~ RUBY_PLATFORM

  class TestPrismFixup < Test::Unit::TestCase
    def test_rewrite_ruby_namespace
      src = <<~RUBY
        module Prism
          class Compiler < ::Prism::Compiler; end
          autoload :Visitor, "prism/visitor"
          require "prism/serialize"
          require_relative "prism/node"
          Prism.parse(source) #: Prism::node
          NotPrism::Prism
        end
      RUBY
      expected = <<~RUBY
        module Ruby::Prism
          class Compiler < ::Ruby::Prism::Compiler; end
          autoload :Visitor, "ruby/prism/visitor"
          require "ruby/prism/serialize"
          require_relative "prism/node"
          Ruby::Prism.parse(source) #: Ruby::Prism::node
          NotPrism::Prism
        end
      RUBY
      assert_equal(expected, SyncDefaultGems.prism_rewrite_ruby(src))
      assert_equal(%[require "ruby/prism"\n], SyncDefaultGems.prism_rewrite_ruby(%[require "prism"\n]))
    end

    def test_rewrite_ruby_is_idempotent
      src = %[module Ruby::Prism\n  Ruby::Prism.parse(x)\nend\n]
      assert_equal(src, SyncDefaultGems.prism_rewrite_ruby(src))
    end

    def test_rewrite_c_namespace
      src = %[rb_cPrism = rb_define_module("Prism"); /* Prism::Scope */ rb_cPrismNode\n]
      expected = %[VALUE mRuby = rb_define_module("Ruby"); rb_cPrism = rb_define_module_under(mRuby, "Prism"); /* Prism::Scope */ rb_cPrismNode\n]
      assert_equal(expected, SyncDefaultGems.prism_rewrite_c(src))
    end

    def test_rewrite_erb_template
      src = <<~ERB
        module Prism
          <%- nodes.each do |node| -%>
          <%- if node.is_a?(Prism::Template::NodeField) -%>
          class <%= node.name %> < Node; end #: Prism::node
          <%- end -%>
        end
      ERB
      expected = <<~ERB
        module Ruby::Prism
          <%- nodes.each do |node| -%>
          <%- if node.is_a?(Ruby::Prism::Template::NodeField) -%>
          class <%= node.name %> < Node; end #: Ruby::Prism::node
          <%- end -%>
        end
      ERB
      assert_equal(expected, SyncDefaultGems.prism_rewrite_ruby(src))
    end
  end

  class TestReplaceRdocRef < Test::Unit::TestCase
    DOCS = "https://docs.ruby-lang.org/en/master"

    def assert_replace_rdoc_ref(expected, src)
      Dir.mktmpdir do |dir|
        file = File.join(dir, "test.rb")
        File.binwrite(file, src)
        assert_equal(expected != src, SyncDefaultGems.replace_rdoc_ref(file))
        assert_equal(expected, File.binread(file))
      end
    end

    def test_class
      assert_replace_rdoc_ref("# [rdoc-ref:Net::HTTP]\n", "# [#{DOCS}/Net/HTTP.html]\n")
    end

    def test_method
      assert_replace_rdoc_ref("# [rdoc-ref:Net::HTTP#get]\n", "# [#{DOCS}/Net/HTTP.html#method-i-get]\n")
      assert_replace_rdoc_ref("# [rdoc-ref:Net::HTTP.start]\n", "# [#{DOCS}/Net/HTTP.html#method-c-start]\n")
      assert_replace_rdoc_ref("# [rdoc-ref:Net::HTTP#max_version=]\n", "# [#{DOCS}/Net/HTTP.html#attribute-i-max_version-3D]\n")
    end

    def test_label
      assert_replace_rdoc_ref("# [rdoc-ref:Net::HTTP@Proxies]\n", "# [#{DOCS}/Net/HTTP.html#class-Net::HTTP-label-Proxies]\n")
      assert_replace_rdoc_ref("# [rdoc-ref:Net::HTTP@Proxies]\n", "# [#{DOCS}/Net/HTTP.html#label-Proxies]\n")
    end

    def test_rdoc_page
      assert_replace_rdoc_ref("# [rdoc-ref:syntax.rdoc]\n", "# [#{DOCS}/syntax_rdoc.html]\n")
      assert_replace_rdoc_ref("# [rdoc-ref:syntax.rdoc@Literals]\n", "# [#{DOCS}/doc/syntax_rdoc.html#label-Literals]\n")
    end

    def test_unknown_anchor
      src = "# [#{DOCS}/Object.html#class-object-whats-here]\n"
      assert_replace_rdoc_ref(src, src)
      assert_replace_rdoc_ref("# [rdoc-ref:Net::HTTP#get]\n#{src}", "# [#{DOCS}/Net/HTTP.html#method-i-get]\n#{src}")
    end
  end

  class TestUpdateDefaultGems < Test::Unit::TestCase
    include CaptureProcessOutput

    def setup
      super
      @target = nil
      pend "No git" unless system("git --version", out: IO::NULL)
      @testdir = Dir.mktmpdir("update")
      @git_config = %W"HOME GIT_CONFIG_GLOBAL".each_with_object({}) {|k, c| c[k] = ENV[k]}
      ENV["HOME"] = @testdir
      ENV["GIT_CONFIG_GLOBAL"] = @testdir + "/gitconfig"
      git(*%W"config --global user.email test@ruby-lang.org")
      git(*%W"config --global user.name Ruby")

      @target = "update-test"
      SyncDefaultGems::REPOSITORIES[@target] = SyncDefaultGems.repo(
        ["ruby/#{@target}", "default"],
        [["lib", "lib"]],
      )

      @rubydir = "#{@testdir}/upstream/ruby"
      @gemdir = "#{@testdir}/ruby/#{@target}"
      init_repo(@rubydir, "master", "ruby.c")
      init_repo("#{@testdir}/upstream/#{@target}", "default", "lib/#{@target}.rb")
      git(*%W"clone -q #{@testdir}/upstream/#{@target} #{@gemdir}")
      git(*%W"remote add ruby-core #{@rubydir}", chdir: @gemdir)

      # update_default_gems looks for the gem at "../../#{author}/#{repository}".
      @origdir = Dir.pwd
      Dir.mkdir("#{@testdir}/ruby/ruby")
      Dir.chdir("#{@testdir}/ruby/ruby")
    end

    def teardown
      if @target
        Dir.chdir(@origdir)
        SyncDefaultGems::REPOSITORIES.delete(@target)
        ENV.update(@git_config)
        FileUtils.rm_rf(@testdir)
      end
      super
    end

    def git(*commands, **opts)
      system("git", *commands, exception: true, **opts)
    end

    def init_repo(dir, branch, file)
      git(*%W"init -q -b #{branch} #{dir}")
      FileUtils.mkdir_p(File.dirname(File.join(dir, file)))
      File.write(File.join(dir, file), ":ok\n")
      git(*%W"add .", chdir: dir)
      git(*%W"commit -q -m", "Initialize", chdir: dir)
    end

    def read_git(*commands, chdir: @gemdir)
      IO.popen(%W[git -C #{chdir}] + commands, &:read).chomp
    end

    def assert_update
      out = capture_process_output_to([STDOUT, STDERR]) do
        SyncDefaultGems.update_default_gems(@target)
      end
      # Checking ruby-core out costs a full walk of the ruby/ruby tree.
      assert_not_match(/ruby-core/, read_git(*%W"reflog --format=%gs HEAD"), out)
      out
    end

    def test_leaves_the_repository_on_its_own_branch
      out = assert_update
      assert_equal("* default", read_git(*%W"branch --list"), out)
    end

    def test_fetches_commits_to_cherry_pick
      sha = read_git(*%W"rev-parse master", chdir: @rubydir)
      out = assert_update
      assert_equal(sha, read_git(*%W"rev-parse ruby-core/master"), out)
    end

    def update_release(version)
      latest_release = SyncDefaultGems.method(:latest_release)
      EnvUtil.suppress_warning {SyncDefaultGems.define_singleton_method(:latest_release) {|_| version}}
      result = nil
      out = capture_process_output_to([STDOUT, STDERR]) do
        result = SyncDefaultGems.update_default_gems(@target, release: true)
      end
      [result, out]
    ensure
      EnvUtil.suppress_warning {SyncDefaultGems.define_singleton_method(:latest_release, latest_release)}
    end

    def test_release_checks_out_the_published_version
      upstream = "#{@testdir}/upstream/#{@target}"
      git(*%W"tag v1.0.0", chdir: upstream)
      released = read_git(*%W"rev-parse HEAD", chdir: upstream)
      git(*%W"commit -q --allow-empty -m Unreleased", chdir: upstream)
      # Sorts after the release, like a tag fetched from ruby/ruby.
      git(*%W"tag v4.0.2", chdir: upstream)
      result, out = update_release("1.0.0")
      assert_true(result, out)
      assert_equal(released, read_git(*%W"rev-parse HEAD"), out)
    end

    def test_release_without_tag
      result, out = update_release("1.0.0")
      assert_false(result, out)
      assert_match(/No tag for #{@target}-1\.0\.0/, out)
    end
  end if /darwin|linux/ =~ RUBY_PLATFORM
end
