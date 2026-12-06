import re,os,shutil,subprocess
g=open('cpp/grammar.js',encoding='utf8').read()
def rep(s,old,new,count=1):
    assert s.count(old)>=1,old
    return s.replace(old,new,count)
steps={}
# (a) literals
a=rep(g,"    _string: $ => choice(","""    string_literal: $ => seq(
      choice('L"', 'u"', 'U"', 'u8"', '"', 'n"', 'f"'),
      repeat(choice(
        alias(token.immediate(prec(1, /[^\\\\"\\n]+/)), $.string_content),
        $.escape_sequence,
      )),
      '"',
    ),

    _string: $ => choice(""")
steps['a']=a
# (b) decorators
b=a
b=rep(b,"    _top_level_item: ($, original) => choice(","    _top_level_item: ($, original) => choice(\n      $.ue_decorator,")
b=rep(b,"    _block_item: ($, original) => choice(","    _block_item: ($, original) => choice(\n      $.ue_decorator,")
b=rep(b,"    _field_declaration_list_item: ($, original) => choice(\n      original,","    _field_declaration_list_item: ($, original) => choice(\n      original,\n      $.ue_decorator,")
b=rep(b,"    string_literal: $ => seq(","""    ue_decorator: $ => seq(
      field('name', choice('UCLASS', 'UFUNCTION', 'UPROPERTY', 'USTRUCT', 'UENUM', 'UINTERFACE')),
      '(',
      commaSep($.ue_decorator_argument),
      ')',
    ),

    ue_decorator_argument: $ => choice(
      seq(field('key', $.identifier), '=', field('value', $.expression)),
      field('value', $.expression),
    ),

    string_literal: $ => seq(""")
steps['b']=b
# (c) optional ';' after type bodies
c=b
c=rep(c,"    _top_level_item: ($, original) => choice(\n","    _top_level_item: ($, original) => choice(\n      $.unterminated_type_declaration,\n")
c=rep(c,"    _block_item: ($, original) => choice(\n","    _block_item: ($, original) => choice(\n      $.unterminated_type_declaration,\n")
c=rep(c,"    ue_decorator: $ => seq(","""    unterminated_type_declaration: $ => prec(-2, choice($.class_specifier, $.struct_specifier, $.enum_specifier)),

    ue_decorator: $ => seq(""")
steps['c']=c
# (d) default stmt
d=c
d=rep(d,"      original,\n      $.ue_decorator,","      original,\n      $.ue_decorator,\n      $.ue_default_statement,")
d=rep(d,"    ue_decorator: $ => seq(","""    ue_default_statement: $ => seq('default', $.expression, ';'),

    ue_decorator: $ => seq(""")
steps['d']=d
# (e) event/delegate, mixin, access, &in/&out
e=d
e=rep(e,"    _top_level_item: ($, original) => choice(\n","    _top_level_item: ($, original) => choice(\n      $.ue_delegate_declaration,\n")
e=rep(e,"    _block_item: ($, original) => choice(\n","    _block_item: ($, original) => choice(\n      $.ue_delegate_declaration,\n")
e=rep(e,"      $.ue_default_statement,","      $.ue_default_statement,\n      $.ue_delegate_declaration,\n      $.ue_access_declaration,")
e=rep(e,"    ue_decorator: $ => seq(","""    ue_delegate_declaration: $ => seq(choice('event', 'delegate'), $.declaration),

    ue_access_declaration: $ => seq('access', $.identifier, '=', commaSep1(choice($.identifier, $.access_specifier, $.string_literal)), ';'),

    ue_decorator: $ => seq(""")
e=rep(e,"    _declaration_modifiers: ($, original) => choice(\n      original,\n      'virtual',","    _declaration_modifiers: ($, original) => choice(\n      original,\n      'virtual',\n      'mixin',\n      $.access_specifier,")
e=rep(e,"reference_declarator: $ => prec.dynamic(1, prec.right(seq(choice('&', '&&'), $._declarator))),","reference_declarator: $ => prec.dynamic(1, prec.right(seq(choice('&', '&&'), optional(choice('in', 'out', 'inout')), $._declarator))),")
steps['e']=e
for k,v in steps.items():
    d_='cpp_'+k
    os.makedirs(d_,exist_ok=True)
    if not os.path.exists(d_+'/tree-sitter.json'):
        for f in ('tree-sitter.json','package.json'): shutil.copy('cpp/'+f,d_+'/'+f)
        shutil.copytree('cpp/src',d_+'/src',dirs_exist_ok=True)
    open(d_+'/grammar.js','w',encoding='utf8').write(v)
print('ok')
