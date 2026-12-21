# -*- encoding: utf-8 -*-
require_relative '../../spec_helper'

ruby_version_is "4.1" do
  describe "Symbol#foldcase" do
    it "returns a Symbol" do
      :glark.foldcase.should.instance_of?(Symbol)
    end

    it "case folds uppercase ASCII characters" do
      :lOwEr.foldcase.should == :lower
    end

    it "case folds all Unicode characters" do
      "ÄÖÜ".to_sym.foldcase.should == :"äöü"
      "Straße".to_sym.foldcase.should == :strasse
    end

    it "takes the options of String#foldcase" do
      "CÅR".to_sym.foldcase(:ascii).should == :"cÅr"
      "Iö".to_sym.foldcase(:ascii, :turkic).should == :"ıö"
    end

    it "does not allow the :fold option" do
      -> { :abc.foldcase(:fold) }.should.raise(ArgumentError)
    end
  end
end
