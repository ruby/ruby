require 'test/unit'
require 'tmpdir'
require 'fileutils'
require 'open3'

class TestLastRev < Test::Unit::TestCase
  def setup
    omit '/bin/sh is not available' unless File.executable?('/bin/sh')
    omit 'git command is not available' unless system('git', '--version', out: File::NULL, err: File::NULL)

    @tmpdir = Dir.mktmpdir
    @upstream = File.join(@tmpdir, 'upstream')
    @repo = File.join(@tmpdir, 'repo')
    @env = {
      'GIT_CONFIG_GLOBAL' => File.join(@tmpdir, 'gitconfig'),
      'GIT_CONFIG_NOSYSTEM' => '1',
      'GIT_AUTHOR_NAME' => 'author', 'GIT_AUTHOR_EMAIL' => 'author@example.com',
      'GIT_COMMITTER_NAME' => 'author', 'GIT_COMMITTER_EMAIL' => 'author@example.com',
    }
    git('init', '--quiet', @upstream)
    git('-C', @upstream, 'commit', '--quiet', '--allow-empty', '-m', 'Initial revision')
    git('clone', '--quiet', @upstream, @repo)

    @lastrev = File.expand_path('../../tool/lastrev', __dir__)
  end

  def teardown
    FileUtils.rm_rf(@tmpdir) if @tmpdir
  end

  def test_no_title_without_local_commits
    assert_not_include(lastrev, 'RUBY_LAST_COMMIT_TITLE')
  end

  def test_title
    commit('Fix something')
    assert_match(/^#define RUBY_LAST_COMMIT_TITLE "Fix something\\+n"$/, lastrev)
  end

  def test_title_with_double_quotes
    commit('Revert "Fix something"')
    assert_match(/^#define RUBY_LAST_COMMIT_TITLE "Revert \\"Fix something\\"\\+n"$/, lastrev)
  end

  private

  def commit(title)
    git('-C', @repo, 'commit', '--quiet', '--allow-empty', '-m', title)
  end

  def lastrev
    out, status = Open3.capture2(@env, '/bin/sh', @lastrev, @repo)
    assert_predicate(status, :success?)
    out
  end

  def git(*cmd)
    out, status = Open3.capture2e(@env, 'git', *cmd)
    assert_predicate(status, :success?, out)
  end
end
