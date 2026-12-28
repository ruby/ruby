# frozen_string_literal: false
require 'test/unit'
require 'tmpdir'
begin
  require '-test-/win32/reparse_point'
rescue LoadError
  return
end

if /mswin|mingw/ =~ RUBY_PLATFORM
  module Bug::Win32
    class TestReparsePoint < Test::Unit::TestCase
      TAG_MOUNT_POINT = 0xA0000003
      TAG_SYMLINK = 0xA000000C
      BUFFER_SIZE = 220

      def setup
        @root = Dir.mktmpdir
        @link = File.join(@root, "link")
      end

      def teardown
        begin
          Dir.rmdir(@link)
        rescue SystemCallError
          File.unlink(@link) rescue nil
        end
        Dir.rmdir(@root)
      end

      def set_junction(substitute, print)
        substitute = substitute.encode("UTF-16LE").b
        print = print.encode("UTF-16LE").b
        body = [0, substitute.bytesize, substitute.bytesize + 2, print.bytesize].pack("v4")
        body << substitute << "\0\0" << print << "\0\0"
        Dir.mkdir(@link)
        Bug::Win32.set_reparse_point(@link, [TAG_MOUNT_POINT, body.bytesize, 0].pack("Vvv") << body)
        8 + body.bytesize
      end

      def set_symlink(substitute, print)
        substitute = substitute.encode("UTF-16LE").b
        print = print.encode("UTF-16LE").b
        body = [0, substitute.bytesize, substitute.bytesize, print.bytesize, 1].pack("v4V")
        body << substitute << print
        File.write(@link, "")
        begin
          Bug::Win32.set_reparse_point(@link, [TAG_SYMLINK, body.bytesize, 0].pack("Vvv") << body)
        rescue Errno::EACCES, Errno::EPERM
          omit "need privilege"
        end
        8 + body.bytesize
      end

      def assert_link(target)
        assert_equal(target, File.readlink(@link))
        assert_send([File, :symlink?, @link])
        assert_equal("link", File.lstat(@link).ftype)
        assert_equal(["link"], Dir.children(@root))
      end

      def assert_not_link
        assert_raise(Errno::EINVAL) {File.readlink(@link)}
        assert_not_send([File, :symlink?, @link])
        assert_equal("directory", File.lstat(@link).ftype)
        assert_equal(["link"], Dir.children(@root))
        assert_equal([@link], Dir.glob("#{@root}/*"))
      end

      def test_junction_without_prefix
        ["C:\\foo", "abcdefgh", "\\DosDevices\\C:\\foo", "\\\\?\\C:\\foo"].each do |substitute|
          set_junction(substitute, "C:\\foo")
          assert_not_link
          Dir.rmdir(@link)
        end
      end

      def test_junction_shorter_than_prefix
        ["", "\\", "\\?", "\\??"].each do |substitute|
          ["C:\\foo", "C:\\" + "p" * 147].each do |print|
            set_junction(substitute, print)
            assert_not_link
            Dir.rmdir(@link)
          end
        end
      end

      def test_junction_empty_name
        set_junction("\\??\\", "C:\\foo")
        assert_link("")
      end

      def test_junction_around_buffer_size
        assert_equal(BUFFER_SIZE, set_junction("\\??\\C:\\" + "a" * 93, ""))
        Dir.rmdir(@link)
        (90..98).each do |n|
          ["", "p", "p" * 100].each do |print|
            set_junction("\\??\\C:\\" + "a" * n, print)
            assert_link("C:/" + "a" * n)
            Dir.rmdir(@link)
          end
        end
      end

      def test_symlink_around_buffer_size
        assert_equal(BUFFER_SIZE, set_symlink("s" * 50, "p" * 50))
        assert_link("p" * 50)
        File.unlink(@link)
        [[49, 50], [51, 50], [54, 50], [150, 50], [50, 150]].each do |s, p|
          set_symlink("s" * s, "p" * p)
          assert_link("p" * p)
          File.unlink(@link)
        end
      end
    end
  end
end
