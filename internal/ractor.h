#ifndef INTERNAL_RACTOR_H                                /*-*-C-*-vi:se ft=c:*/
#define INTERNAL_RACTOR_H

void rb_ractor_ensure_main_ractor(const char *msg);
bool rb_class_field_shareable_p(VALUE klass, VALUE val, VALUE *chain_out);
void rb_ractor_check_cvar_read(VALUE klass, ID id, VALUE val);
void rb_ractor_check_class_ivar_read(VALUE klass, ID id, VALUE val);

enum rb_class_field_answer {
    RB_CLASS_FIELD_NONE,        // not defined
    RB_CLASS_FIELD_SHAREABLE,   // the value, shareable now
    RB_CLASS_FIELD_UNSHAREABLE, // defined but unshareable: *chain says why
};
struct rb_classext_struct;
int rb_ractor_class_field_ask(VALUE klass, struct rb_classext_struct *ext, ID id, VALUE *val, VALUE *chain);

RUBY_SYMBOL_EXPORT_BEGIN
RUBY_SYMBOL_EXPORT_END

#endif /* INTERNAL_RACTOR_H */
