# frozen_string_literal: false
require_relative 'base'

class TestMkmfExtconfH < TestMkmf
  def test_with_objects
    File.write("foo.c", "")
    mkmf {create_makefile("foo", ".")}
    assert_file.exist?("extconf.h")
  end

  def test_without_objects
    File.write("extconf.h", "")
    mkmf {create_makefile("foo", ".")}
    assert_file.not_exist?("extconf.h")
  end
end
