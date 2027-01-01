#!/usr/bin/env python3
"""A checker for the warm-up scripts (Squirrel 3, as the game's VScript uses).

It reads a .nut file the way the game's compiler does and reports:
  - syntax errors (with the line), which would stop the whole script loading;
  - names used inside ::WU.* methods that are not a local, a parameter, a
    member of ::WU, a root name or a known game function (a typo or a
    missing function, which fails only when that line runs);
  - names used inside ::WU_* root functions that only exist as ::WU members
    (in a root function a bare name looks in the root table, not in ::WU).

    python3 tools/generate_game_routine_files.py --joined joined.nut
    python3 tools/check_warmup_scripts.py joined.nut assets/game_routine/*.nut

Run it after any change to the warm-up scripts (3 Dec 2026). It was checked
against the scripts that ran in the game (no false alarms) and against
planted mistakes (all caught).
"""
import re
import sys

KEYWORDS = {
    'local', 'function', 'if', 'else', 'while', 'do', 'for', 'foreach', 'in', 'return', 'break',
    'continue', 'try', 'catch', 'throw', 'null', 'true', 'false', 'this', 'base', 'delete',
    'clone', 'typeof', 'instanceof', 'resume', 'yield', 'switch', 'case', 'default', 'class',
    'extends', 'constructor', 'const', 'enum', 'static', 'rawcall', '__LINE__', '__FILE__',
}

TOKEN_RE = re.compile(r'''
    (?P<ws>[ \t\r]+)
  | (?P<nl>\n)
  | (?P<lcomment>//[^\n]*|\#[^\n]*)
  | (?P<bcomment>/\*.*?\*/)
  | (?P<vstring>@"(?:[^"]|"")*")
  | (?P<string>"(?:\\.|[^"\\\n])*")
  | (?P<char>'(?:\\.|[^'\\\n])')
  | (?P<number>0[xX][0-9a-fA-F]+|(?:\d+\.\d*|\.\d+|\d+)(?:[eE][+-]?\d+)?)
  | (?P<ident>[A-Za-z_][A-Za-z_0-9]*)
  | (?P<op><=>|>>>=|>>>|<<=|>>=|<-|::|==|!=|<=|>=|&&|\|\||\+\+|--|\+=|-=|\*=|/=|%=|<<|>>|\.\.\.|[-+*/%=<>!~&|^?:;,.(){}\[\]@])
''', re.S | re.X)


class Tok:
    __slots__ = ('kind', 'text', 'line', 'nlbefore')

    def __init__(self, kind, text, line, nlbefore):
        self.kind, self.text, self.line, self.nlbefore = kind, text, line, nlbefore

    def __repr__(self):
        return '%s(%r)@%d' % (self.kind, self.text, self.line)


# Cuts a script into words.
def lex(src):
    toks = []
    pos, line, nl = 0, 1, True
    while pos < len(src):
        m = TOKEN_RE.match(src, pos)
        if not m:
            raise SyntaxError('line %d: cannot read %r' % (line, src[pos:pos + 20]))
        kind = m.lastgroup
        text = m.group(kind)
        if kind in ('ws',):
            pass
        elif kind == 'nl':
            line += 1
            nl = True
        elif kind in ('lcomment',):
            pass
        elif kind == 'bcomment':
            line += text.count('\n')
            if '\n' in text:
                nl = True
        else:
            # The game's script engine cannot read numbers written with an
            # exponent such as 1e9 (23 Dec 2026: one in 060 stopped every
            # routine from loading in the game, though the test rig took it).
            if kind == 'number' and not text.lower().startswith('0x') and 'e' in text.lower():
                raise SyntaxError('line %d: the game cannot read the number %s, write it out in full' % (line, text))
            if kind == 'ident' and text in KEYWORDS:
                kind = 'kw'
            toks.append(Tok(kind, text, line, nl))
            if kind in ('string', 'vstring'):
                line += text.count('\n')
            nl = False
        pos = m.end()
    toks.append(Tok('eof', '', line, True))
    return toks


class Scope:
    def __init__(self, parent=None, func=None):
        self.parent, self.names, self.func = parent, set(), func

    def has(self, n):
        s = self
        while s:
            if n in s.names:
                return True
            s = s.parent
        return False


class Func:
    def __init__(self, owner, name, line):
        self.owner, self.name, self.line = owner, name, line  # owner: 'WU', 'root', 'BB', 'other'
        self.uses = []  # (name, line, scope-has)


# Reads a script the way the game does and notes what it defines and uses.
class Parser:
    def __init__(self, toks):
        self.t, self.i = toks, 0
        self.scope = Scope()
        self.funcs = []
        self.func = None
        self.defs = {'root': set(), 'WU': set(), 'BB': set()}
        self.errors = []

    # -- helpers
    def peek(self, k=0):
        return self.t[min(self.i + k, len(self.t) - 1)]

    def at(self, text, k=0):
        tk = self.peek(k)
        return tk.kind in ('op', 'kw') and tk.text == text

    def next(self):
        tk = self.t[self.i]
        self.i += 1
        return tk

    def expect(self, text):
        tk = self.next()
        if tk.text != text or tk.kind not in ('op', 'kw'):
            raise SyntaxError('line %d: expected %r, found %r' % (tk.line, text, tk.text))
        return tk

    def ident(self):
        tk = self.next()
        if tk.kind != 'ident' and not (tk.kind == 'kw' and tk.text == 'constructor'):
            raise SyntaxError('line %d: expected a name, found %r' % (tk.line, tk.text))
        return tk.text

    def end_statement(self):
        if self.at(';'):
            self.next()
            return
        tk = self.peek()
        if tk.kind == 'eof' or tk.nlbefore or (tk.kind == 'op' and tk.text == '}'):
            return
        raise SyntaxError('line %d: missing end of statement before %r' % (tk.line, tk.text))

    def use(self, name, line):
        if self.func is not None:
            self.func.uses.append((name, line, self.scope.has(name)))

    def push(self):
        self.scope = Scope(self.scope, self.func)

    def pop(self):
        self.scope = self.scope.parent

    # -- statements
    def program(self):
        while self.peek().kind != 'eof':
            self.statement()
        return self

    def block(self):
        self.expect('{')
        self.push()
        while not self.at('}'):
            if self.peek().kind == 'eof':
                raise SyntaxError('line %d: a { is never closed' % self.peek().line)
            self.statement()
        self.expect('}')
        self.pop()

    # Reads one statement.
    def statement(self):
        tk = self.peek()
        if tk.kind == 'op' and tk.text == ';':
            self.next()
            return
        if tk.kind == 'op' and tk.text == '{':
            self.block()
            return
        if tk.kind == 'kw':
            w = tk.text
            if w == 'local':
                self.next()
                if self.at('function'):
                    self.next()
                    name = self.ident()
                    self.scope.names.add(name)
                    self.funcbody('other', name, tk.line)
                    return
                while True:
                    name = self.ident()
                    if self.at('='):
                        self.next()
                        self.expr()
                    self.scope.names.add(name)
                    if self.at(','):
                        self.next()
                        continue
                    break
                self.end_statement()
                return
            if w == 'function':
                self.next()
                parts = [self.ident()]
                while self.at('.') or self.at('::'):
                    self.next()
                    parts.append(self.ident())
                self.funcbody('other', '.'.join(parts), tk.line)
                return
            if w == 'if':
                self.next(); self.expect('('); self.expr(); self.expect(')')
                self.statement()
                if self.at('else'):
                    self.next()
                    self.statement()
                return
            if w == 'while':
                self.next(); self.expect('('); self.expr(); self.expect(')')
                self.statement()
                return
            if w == 'do':
                self.next(); self.statement(); self.expect('while'); self.expect('('); self.expr(); self.expect(')')
                self.end_statement()
                return
            if w == 'for':
                self.next(); self.expect('(')
                self.push()
                if not self.at(';'):
                    if self.at('local'):
                        self.next()
                        while True:
                            name = self.ident()
                            if self.at('='):
                                self.next(); self.expr()
                            self.scope.names.add(name)
                            if self.at(','):
                                self.next(); continue
                            break
                    else:
                        self.exprlist()
                self.expect(';')
                if not self.at(';'):
                    self.expr()
                self.expect(';')
                if not self.at(')'):
                    self.exprlist()
                self.expect(')')
                self.statement()
                self.pop()
                return
            if w == 'foreach':
                self.next(); self.expect('(')
                a = self.ident()
                names = [a]
                if self.at(','):
                    self.next()
                    names.append(self.ident())
                self.expect('in')
                self.expr()
                self.expect(')')
                self.push()
                self.scope.names.update(names)
                self.statement()
                self.pop()
                return
            if w in ('return', 'yield'):
                self.next()
                nt = self.peek()
                if not (nt.nlbefore or nt.kind == 'eof' or (nt.kind == 'op' and nt.text in (';', '}'))):
                    self.expr()
                self.end_statement()
                return
            if w in ('break', 'continue'):
                self.next()
                self.end_statement()
                return
            if w == 'try':
                self.next(); self.statement(); self.expect('catch'); self.expect('(')
                name = self.ident()
                self.expect(')')
                self.push()
                self.scope.names.add(name)
                self.statement()
                self.pop()
                return
            if w == 'throw':
                self.next(); self.expr(); self.end_statement()
                return
            if w == 'switch':
                self.next(); self.expect('('); self.expr(); self.expect(')'); self.expect('{')
                while not self.at('}'):
                    if self.at('case'):
                        self.next(); self.expr(); self.expect(':')
                    elif self.at('default'):
                        self.next(); self.expect(':')
                    else:
                        self.statement()
                self.expect('}')
                return
            if w in ('const', 'enum', 'class'):
                raise SyntaxError('line %d: %s is not handled by this checker' % (tk.line, w))
        self.exprlist()
        self.end_statement()

    # Reads the inside of a function.
    def funcbody(self, owner, name, line):
        f = Func(owner, name, line)
        self.funcs.append(f)
        saved_func, saved_scope = self.func, self.scope
        self.func = f
        self.scope = Scope(saved_scope, f)
        self.expect('(')
        while not self.at(')'):
            if self.at('...'):
                self.next()
                self.scope.names.add('vargv')
            else:
                pn = self.ident()
                self.scope.names.add(pn)
                if self.at('='):
                    self.next()
                    self.expr()
            if self.at(','):
                self.next()
        self.expect(')')
        if self.at(':'):  # free variables
            self.next(); self.expect('(')
            while not self.at(')'):
                self.scope.names.add(self.ident())
                if self.at(','):
                    self.next()
            self.expect(')')
        self.block()
        self.func, self.scope = saved_func, saved_scope

    # -- expressions
    def exprlist(self):
        self.expr()
        while self.at(','):
            self.next()
            self.expr()

    ASSIGN = {'=', '<-', '+=', '-=', '*=', '/=', '%=', '<<=', '>>=', '>>>='}

    # Reads one sum or value.
    def expr(self):
        start = self.i
        target = self.ternary()
        if self.peek().kind == 'op' and self.peek().text in self.ASSIGN:
            op = self.next().text
            # Note what "::X <- value" and "::WU.X <- value" define.
            names = [t.text for t in self.t[start:self.i - 1]]
            if op == '<-':
                if len(names) == 2 and names[0] == '::':
                    self.defs['root'].add(names[1])
                elif len(names) == 4 and names[0] == '::' and names[2] == '.' and names[1] in self.defs:
                    self.defs[names[1]].add(names[3])
            owner = None
            if len(names) == 4 and names[0] == '::' and names[1] in ('WU', 'BB'):
                owner = names[1]
            elif len(names) == 2 and names[0] == '::':
                owner = 'root'
            if owner and self.at('function'):
                tk = self.next()
                self.funcbody(owner, ''.join(names), tk.line)
                return
            self.expr()

    def ternary(self):
        self.binary(0)
        if self.at('?'):
            self.next()
            self.expr()
            self.expect(':')
            self.expr()

    LEVELS = [
        ['||'], ['&&'], ['in', 'instanceof'], ['|'], ['^'], ['&'], ['==', '!=', '<=>'],
        ['<', '<=', '>', '>='], ['<<', '>>', '>>>'], ['+', '-'], ['*', '/', '%'],
    ]

    def binary(self, lvl):
        if lvl == len(self.LEVELS):
            self.unary()
            return
        self.binary(lvl + 1)
        while self.peek().kind in ('op', 'kw') and self.peek().text in self.LEVELS[lvl]:
            self.next()
            self.binary(lvl + 1)

    def unary(self):
        tk = self.peek()
        if (tk.kind == 'op' and tk.text in ('-', '!', '~', '++', '--')) or (tk.kind == 'kw' and tk.text in ('typeof', 'delete', 'clone', 'resume')):
            self.next()
            self.unary()
            return
        self.postfix()

    # Reads what follows a value, such as a call or a dot.
    def postfix(self):
        self.primary()
        while True:
            tk = self.peek()
            if tk.kind == 'op' and tk.text == '.':
                self.next()
                # A member name may be a keyword (extra.base ran in the game).
                nt = self.next()
                if nt.kind not in ('ident', 'kw'):
                    raise SyntaxError('line %d: expected a member name, found %r' % (nt.line, nt.text))
            elif tk.kind == 'op' and tk.text == '[' and not tk.nlbefore:
                self.next(); self.expr(); self.expect(']')
            elif tk.kind == 'op' and tk.text == '(' and not tk.nlbefore:
                self.next()
                while not self.at(')'):
                    self.expr()
                    if self.at(','):
                        self.next()
                    elif not self.at(')'):
                        raise SyntaxError('line %d: expected , or ) in a call, found %r' % (self.peek().line, self.peek().text))
                self.expect(')')
            elif tk.kind == 'op' and tk.text in ('++', '--') and not tk.nlbefore:
                self.next()
            else:
                break

    # Reads one plain value.
    def primary(self):
        tk = self.next()
        if tk.kind in ('number', 'string', 'vstring', 'char'):
            return
        if tk.kind == 'kw' and tk.text in ('null', 'true', 'false', 'this', 'base', '__LINE__', '__FILE__'):
            return
        if tk.kind == 'ident':
            self.use(tk.text, tk.line)
            return
        if tk.kind == 'op' and tk.text == '::':
            self.ident()
            return
        if tk.kind == 'op' and tk.text == '(':
            self.expr()
            self.expect(')')
            return
        if tk.kind == 'op' and tk.text == '[':
            while not self.at(']'):
                self.expr()
                if self.at(','):
                    self.next()
            self.expect(']')
            return
        if tk.kind == 'op' and tk.text == '{':
            self.table()
            return
        if tk.kind == 'kw' and tk.text == 'function':
            self.funcbody('other', '<lambda>', tk.line)
            return
        if tk.kind == 'op' and tk.text == '@':
            self.expect('(')
            f = Func('other', '<lambda@>', tk.line)
            raise SyntaxError('line %d: @ lambdas are not handled by this checker' % tk.line)
        raise SyntaxError('line %d: unexpected %r' % (tk.line, tk.text))

    # Reads a table.
    def table(self):
        while not self.at('}'):
            if self.at('function'):
                ftk = self.next()
                name = self.ident()
                self.funcbody('other', name, ftk.line)
            else:
                if self.at('['):
                    self.next(); self.expr(); self.expect(']')
                elif self.peek().kind in ('string',):
                    self.next()
                else:
                    self.ident()
                if self.at('='):
                    self.next()
                elif self.at(':'):
                    self.next()
                else:
                    raise SyntaxError('line %d: expected = in a table, found %r' % (self.peek().line, self.peek().text))
                self.expr()
            if self.at(','):
                self.next()
            elif not self.at('}') and not self.peek().nlbefore:
                raise SyntaxError('line %d: expected , or } in a table, found %r' % (self.peek().line, self.peek().text))
        self.expect('}')


GAME = set('''
Vector Entities Time FrameTime printl print TraceLine TraceLinePlayersIncluded DebugDrawBox DebugDrawBoxAngles
DebugDrawLine DebugDrawText ScriptPrintMessageCenterAll ScriptPrintMessageChatAll ScriptPrintMessageCenterTeam
ScriptPrintMessageChatTeam SendToConsole SendToConsoleServer EntFireByHandle EntFire DoIncludeScript IncludeScript
RandomInt RandomFloat sqrt fabs abs atan2 atan cos sin tan acos asin floor ceil pow exp log log10 format
getroottable getconsttable setroottable getstackinfos ScriptIsWarmupPeriod ScriptGetGameMode ScriptGetGameType
ScriptGetRoundsPlayed ScriptCoopMissionGetMissionNumber GetMapName PrecacheModel PrecacheSound DispatchParticleEffect
type array split strip lstrip rstrip regexp seterrorhandler collectgarbage assert compilestring dummy
EmitSoundOn EmitSoundOff StopSoundOn UniqueString LateBinder Assert DoEntFire ShowMessage ScriptGetPlayerCompletedAchievement
'''.split())


def check(path):
    src = open(path, encoding='utf-8').read()
    toks = lex(src)
    p = Parser(toks)
    p.program()
    return p


# Checks the warm-up scripts for names that do not exist, before the game does.
def main(paths):
    parsers = []
    bad = False
    for path in paths:
        try:
            parsers.append((path, check(path)))
            print('%s: syntax OK' % path)
        except SyntaxError as e:
            bad = True
            print('%s: SYNTAX ERROR %s' % (path, e))
    root, wu, bb = set(), set(), set()
    for _, p in parsers:
        root |= p.defs['root']; wu |= p.defs['WU']; bb |= p.defs['BB']
    # members given in the ::WU <- { ... } and ::BB <- { ... } table literals
    for path, _ in parsers:
        src = open(path, encoding='utf-8').read()
        for owner, store in (('WU', wu), ('BB', bb)):
            m = re.search(r'::%s <- \{(.*?)\n\};' % owner, src, re.S)
            if m:
                for k in re.findall(r'([A-Za-z_][A-Za-z_0-9]*)\s*=', m.group(1)):
                    store.add(k)
    for path, p in parsers:
        for f in p.funcs:
            for name, line, local in f.uses:
                if local or name in GAME:
                    continue
                if f.owner == 'WU':
                    if name in wu or name in root:
                        continue
                    print('%s:%d: in %s, "%s" is not a local, a ::WU member or a root name' % (path, line, f.name, name))
                    bad = True
                elif f.owner == 'BB':
                    if name in bb or name in root:
                        continue
                    print('%s:%d: in %s, "%s" is not a local, a ::BB member or a root name' % (path, line, f.name, name))
                    bad = True
                elif f.owner == 'root':
                    if name in root:
                        continue
                    hint = ' (it is a ::WU member: write c.%s or ::WU.%s)' % (name, name) if name in wu else ''
                    print('%s:%d: in root function %s, "%s" is not a root name%s' % (path, line, f.name, name, hint))
                    bad = True
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
