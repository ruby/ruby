# frozen_string_literal: false
require 'test/unit'
require 'tmpdir'

module Bug
  module Win32
    class TestReparsePoint < Test::Unit::TestCase
      TAG_MOUNT_POINT = 0xA0000003

      def setup
        require '-test-/win32/reparse_point'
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
        Win32.set_reparse_point(@link, [TAG_MOUNT_POINT, body.bytesize, 0].pack("Vvv") << body)
        8 + body.bytesize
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
    end
  end
end if /mswin|mingw/ =~ RUBY_PLATFORM
