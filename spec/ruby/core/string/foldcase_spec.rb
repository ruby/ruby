# -*- encoding: utf-8 -*-
# frozen_string_literal: false
require_relative '../../spec_helper'
require_relative 'fixtures/classes'

ruby_version_is "4.1" do
  describe "String#foldcase" do
    it "returns a copy of self with all characters case folded" do
      "hELLO".foldcase.should == "hello"
      "hello".foldcase.should == "hello"
    end

    it "returns a String in the same encoding as self" do
      "hELLO".encode("US-ASCII").foldcase.encoding.should == Encoding::US_ASCII
    end

    it "works for non-ascii-compatible encodings" do
      "HeLlO".encode("utf-16le").foldcase.should == "hello".encode("utf-16le")
    end

    describe "full Unicode case folding" do
      it "works for all of Unicode with no option" do
        "ÄÖÜ".foldcase.should == "äöü"
      end

      it "case folds special characters" do
        "ß".foldcase.should == "ss"
        "Straße".foldcase.should == "strasse"
      end

      it "updates string metadata" do
        folded = "\u{212A}ING".foldcase

        folded.should == "king"
        folded.size.should == 4
        folded.bytesize.should == 4
        folded.ascii_only?.should == true
      end
    end

    describe "ASCII-only case folding" do
      it "does not case fold non-ASCII characters" do
        "CÅR".foldcase(:ascii).should == "cÅr"
        "ß".foldcase(:ascii).should == "ß"
      end
    end

    describe "full Unicode case folding adapted for Turkic languages" do
      it "case folds characters according to Turkic semantics" do
        "I".foldcase(:turkic).should == "ı"
        "İ".foldcase(:turkic).should == "i"
      end
    end

    it "uses the last of the tailoring options" do
      "I".foldcase(:ascii, :turkic).should == "ı"
      "IÅ".foldcase(:turkic, :ascii).should == "iÅ"
    end

    it "does not allow the :fold option" do
      -> { "ABC".foldcase(:fold) }.should.raise(ArgumentError)
    end

    it "does not allow invalid options" do
      -> { "ABC".foldcase(:invalid_option) }.should.raise(ArgumentError)
    end

    it "returns a String instance for subclasses" do
      StringSpecs::MyString.new("FOObar").foldcase.should.instance_of?(String)
    end
  end

  describe "String#foldcase!" do
    it "modifies self in place" do
      a = "HeLlO"
      a.foldcase!.should.equal?(a)
      a.should == "hello"
    end

    it "modifies self in place for non-ascii-compatible encodings" do
      a = "HeLlO".encode("utf-16le")
      a.foldcase!
      a.should == "hello".encode("utf-16le")
    end

    it "case folds special characters" do
      a = "Straße"
      a.foldcase!
      a.should == "strasse"
    end

    it "takes the options of String#foldcase" do
      a = "CÅR"
      a.foldcase!(:ascii)
      a.should == "cÅr"

      a = "I"
      a.foldcase!(:ascii, :turkic)
      a.should == "ı"
    end

    it "does not allow the :fold option" do
      -> { a = "ABC"; a.foldcase!(:fold) }.should.raise(ArgumentError)
    end

    it "does not allow invalid options" do
      -> { a = "ABC"; a.foldcase!(:invalid_option) }.should.raise(ArgumentError)
    end

    it "returns nil if no modifications were made" do
      a = "hello"
      a.foldcase!.should == nil
      a.should == "hello"
    end

    it "raises a FrozenError when self is frozen" do
      -> { "HeLlo".freeze.foldcase! }.should.raise(FrozenError)
      -> { "hello".freeze.foldcase! }.should.raise(FrozenError)
    end
  end
end
