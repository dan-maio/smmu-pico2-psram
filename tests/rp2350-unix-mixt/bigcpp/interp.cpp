/*
 * interp.cpp - a small interpreter: lexer, recursive-descent parser to a
 * tree of nodes (virtual eval / exec), functions with local variables,
 * integers and integer arrays.
 *
 *   fn main () { var i = 0; while (i < 10) { i = i + 1; } return i; }
 *
 * Statements: var, assignment (x = e; a[i] = e;), if / else, while,
 * return, a call. Expressions: + - * / % < <= > >= == != && || ! and unary
 * minus, calls, a[i], new (n) (an array of n zeros), len (a).
 */
#include "bigcpp.h"
#include "containers.h"

namespace
{
/* ---- values --------------------------------------------------------- */
struct Value
{
  int32_t i   = 0;  /* the integer, or the array's index in Heap */
  bool    arr = false;
};

struct Heap
{
  Vec<Vec<int32_t>*> arrays;
  ~Heap ()
  {
    for (size_t k = 0; k < arrays.size (); ++k)
      delete arrays[k];
  }
};

/* ---- lexer ---------------------------------------------------------- */
enum Tok
{
  T_END,
  T_NUM,
  T_ID,
  T_FN,
  T_VAR,
  T_IF,
  T_ELSE,
  T_WHILE,
  T_RETURN,
  T_OP /* punctuation / operator: text in op */
};

class Lexer
{
public:
  explicit Lexer (const char* s) : p_ (s) { next (); }
  Tok         tok () const { return tok_; }
  int32_t     num () const { return num_; }
  const Str&  id () const { return id_; }
  bool        is (const char* op) const { return tok_ == T_OP && strcmp (op_, op) == 0; }
  int         line () const { return line_; }
  void next ()
  {
    for (;;)
      {
        while (*p_ == ' ' || *p_ == '\t' || *p_ == '\r' || *p_ == '\n')
          if (*p_++ == '\n')
            line_++;
        if (p_[0] == '/' && p_[1] == '/')
          {
            while (*p_ && *p_ != '\n')
              p_++;
            continue;
          }
        break;
      }
    if (*p_ == 0)
      {
        tok_ = T_END;
        return;
      }
    if (*p_ >= '0' && *p_ <= '9')
      {
        num_ = 0;
        while (*p_ >= '0' && *p_ <= '9')
          num_ = num_ * 10 + (*p_++ - '0');
        tok_ = T_NUM;
        return;
      }
    if ((*p_ >= 'a' && *p_ <= 'z') || (*p_ >= 'A' && *p_ <= 'Z') || *p_ == '_')
      {
        const char* b = p_;
        while ((*p_ >= 'a' && *p_ <= 'z') || (*p_ >= 'A' && *p_ <= 'Z') || *p_ == '_'
               || (*p_ >= '0' && *p_ <= '9'))
          p_++;
        id_ = Str (b, size_t (p_ - b));
        static const struct
        {
          const char* w;
          Tok         t;
        } kw[] = { { "fn", T_FN }, { "var", T_VAR }, { "if", T_IF }, { "else", T_ELSE },
                   { "while", T_WHILE }, { "return", T_RETURN } };
        tok_ = T_ID;
        for (const auto& k : kw)
          if (strcmp (id_.c_str (), k.w) == 0)
            tok_ = k.t;
        return;
      }
    static const char* const two[] = { "<=", ">=", "==", "!=", "&&", "||" };
    for (const char* t : two)
      if (p_[0] == t[0] && p_[1] == t[1])
        {
          op_[0] = t[0];
          op_[1] = t[1];
          op_[2] = 0;
          p_ += 2;
          tok_ = T_OP;
          return;
        }
    op_[0] = *p_++;
    op_[1] = 0;
    tok_   = T_OP;
  }

private:
  const char* p_;
  Tok         tok_  = T_END;
  int32_t     num_  = 0;
  Str         id_;
  char        op_[3] = { 0 };
  int         line_ = 1;
};

/* ---- the tree --------------------------------------------------------- */
struct Func;
struct Ctx
{
  Heap*        heap;
  Vec<Func*>*  funcs;
  Value*       locals; /* this call's frame */
  unsigned     depth;
  bool         error;
  uint32_t     steps;  /* nodes evaluated */
};

struct Expr
{
  virtual ~Expr () {}
  virtual Value eval (Ctx& c) = 0;
};

struct Stmt
{
  virtual ~Stmt () {}
  /* true: a return was executed (its value in *ret) */
  virtual bool exec (Ctx& c, Value* ret) = 0;
};

struct Func
{
  Str        name;
  unsigned   nparams = 0, nlocals = 0;
  Vec<Stmt*> body;
  ~Func ()
  {
    for (size_t k = 0; k < body.size (); ++k)
      delete body[k];
  }
};

struct Num : Expr
{
  int32_t v;
  explicit Num (int32_t x) : v (x) {}
  Value eval (Ctx& c) override
  {
    c.steps++;
    Value r;
    r.i = v;
    return r;
  }
};

struct Local : Expr
{
  unsigned slot;
  explicit Local (unsigned s) : slot (s) {}
  Value eval (Ctx& c) override
  {
    c.steps++;
    return c.locals[slot];
  }
};

Vec<int32_t>*
array_of (Ctx& c, const Value& v)
{
  if (!v.arr || v.i < 0 || size_t (v.i) >= c.heap->arrays.size ())
    {
      c.error = true;
      return nullptr;
    }
  return c.heap->arrays[size_t (v.i)];
}

struct Index : Expr
{
  Expr* a;
  Expr* i;
  Index (Expr* x, Expr* y) : a (x), i (y) {}
  ~Index () override
  {
    delete a;
    delete i;
  }
  Value eval (Ctx& c) override
  {
    c.steps++;
    Vec<int32_t>* v = array_of (c, a->eval (c));
    const Value   k = i->eval (c);
    Value         r;
    if (v == nullptr || k.arr || k.i < 0 || size_t (k.i) >= v->size ())
      c.error = true;
    else
      r.i = (*v)[size_t (k.i)];
    return r;
  }
};

struct Unary : Expr
{
  char  op;
  Expr* e;
  Unary (char o, Expr* x) : op (o), e (x) {}
  ~Unary () override { delete e; }
  Value eval (Ctx& c) override
  {
    c.steps++;
    Value r = e->eval (c);
    r.i     = op == '-' ? -r.i : !r.i;
    r.arr   = false;
    return r;
  }
};

/* A binary operator: one class per operator family keeps eval short. */
template <typename Op>
struct Binary : Expr
{
  Expr* l;
  Expr* r;
  Binary (Expr* a, Expr* b) : l (a), r (b) {}
  ~Binary () override
  {
    delete l;
    delete r;
  }
  Value eval (Ctx& c) override
  {
    c.steps++;
    Value out;
    out.i = Op::apply (c, l, r);
    return out;
  }
};

#define BC_ARITH(NAME, EXPR)                                                   \
  struct NAME                                                                  \
  {                                                                            \
    static int32_t apply (Ctx& c, Expr* l, Expr* r)                            \
    {                                                                          \
      const int32_t a = l->eval (c).i, b = r->eval (c).i;                      \
      return EXPR;                                                             \
    }                                                                          \
  };
BC_ARITH (OpAdd, a + b)
BC_ARITH (OpSub, a - b)
BC_ARITH (OpMul, a * b)
BC_ARITH (OpDiv, b == 0 ? (c.error = true, 0) : a / b)
BC_ARITH (OpMod, b == 0 ? (c.error = true, 0) : a % b)
BC_ARITH (OpLt, a < b)
BC_ARITH (OpLe, a <= b)
BC_ARITH (OpGt, a > b)
BC_ARITH (OpGe, a >= b)
BC_ARITH (OpEq, a == b)
BC_ARITH (OpNe, a != b)
#undef BC_ARITH
struct OpAnd
{
  static int32_t apply (Ctx& c, Expr* l, Expr* r) { return l->eval (c).i && r->eval (c).i; }
};
struct OpOr
{
  static int32_t apply (Ctx& c, Expr* l, Expr* r) { return l->eval (c).i || r->eval (c).i; }
};

struct Call : Expr
{
  unsigned    fn;
  Vec<Expr*>  args;
  explicit Call (unsigned f) : fn (f) {}
  ~Call () override
  {
    for (size_t k = 0; k < args.size (); ++k)
      delete args[k];
  }
  Value eval (Ctx& c) override;
};

struct NewArray : Expr
{
  Expr* n;
  explicit NewArray (Expr* x) : n (x) {}
  ~NewArray () override { delete n; }
  Value eval (Ctx& c) override
  {
    c.steps++;
    const Value k = n->eval (c);
    Value       r;
    if (k.arr || k.i < 0 || k.i > 100000)
      {
        c.error = true;
        return r;
      }
    Vec<int32_t>* a = new Vec<int32_t>;
    a->resize (size_t (k.i));
    r.i   = int32_t (c.heap->arrays.size ());
    r.arr = true;
    c.heap->arrays.push (a);
    return r;
  }
};

struct Len : Expr
{
  Expr* a;
  explicit Len (Expr* x) : a (x) {}
  ~Len () override { delete a; }
  Value eval (Ctx& c) override
  {
    c.steps++;
    Vec<int32_t>* v = array_of (c, a->eval (c));
    Value         r;
    r.i = v ? int32_t (v->size ()) : 0;
    return r;
  }
};

struct Assign : Stmt
{
  unsigned slot;
  Expr*    e;
  Assign (unsigned s, Expr* x) : slot (s), e (x) {}
  ~Assign () override { delete e; }
  bool exec (Ctx& c, Value*) override
  {
    c.locals[slot] = e->eval (c);
    return false;
  }
};

struct Store : Stmt
{
  Expr* a;
  Expr* i;
  Expr* e;
  Store (Expr* x, Expr* y, Expr* z) : a (x), i (y), e (z) {}
  ~Store () override
  {
    delete a;
    delete i;
    delete e;
  }
  bool exec (Ctx& c, Value*) override
  {
    Vec<int32_t>* v = array_of (c, a->eval (c));
    const Value   k = i->eval (c);
    const Value   x = e->eval (c);
    if (v == nullptr || k.arr || k.i < 0 || size_t (k.i) >= v->size ())
      c.error = true;
    else
      (*v)[size_t (k.i)] = x.i;
    return false;
  }
};

struct Block : Stmt
{
  Vec<Stmt*> s;
  ~Block () override
  {
    for (size_t k = 0; k < s.size (); ++k)
      delete s[k];
  }
  bool exec (Ctx& c, Value* ret) override
  {
    for (size_t k = 0; k < s.size () && !c.error; ++k)
      if (s[k]->exec (c, ret))
        return true;
    return false;
  }
};

struct If : Stmt
{
  Expr* cond;
  Stmt* yes;
  Stmt* no;
  If (Expr* c, Stmt* y, Stmt* n) : cond (c), yes (y), no (n) {}
  ~If () override
  {
    delete cond;
    delete yes;
    delete no;
  }
  bool exec (Ctx& c, Value* ret) override
  {
    if (cond->eval (c).i)
      return yes->exec (c, ret);
    return no ? no->exec (c, ret) : false;
  }
};

struct While : Stmt
{
  Expr* cond;
  Stmt* body;
  While (Expr* c, Stmt* b) : cond (c), body (b) {}
  ~While () override
  {
    delete cond;
    delete body;
  }
  bool exec (Ctx& c, Value* ret) override
  {
    while (!c.error && cond->eval (c).i)
      if (body->exec (c, ret))
        return true;
    return false;
  }
};

struct Return : Stmt
{
  Expr* e;
  explicit Return (Expr* x) : e (x) {}
  ~Return () override { delete e; }
  bool exec (Ctx& c, Value* ret) override
  {
    *ret = e->eval (c);
    return true;
  }
};

struct ExprStmt : Stmt
{
  Expr* e;
  explicit ExprStmt (Expr* x) : e (x) {}
  ~ExprStmt () override { delete e; }
  bool exec (Ctx& c, Value*) override
  {
    (void)e->eval (c);
    return false;
  }
};

constexpr unsigned kMaxDepth = 200, kMaxLocals = 32;

Value
Call::eval (Ctx& c)
{
  c.steps++;
  Value r;
  Func* f = (*c.funcs)[fn];
  if (c.depth >= kMaxDepth || args.size () != f->nparams)
    {
      c.error = true;
      return r;
    }
  Value frame[kMaxLocals];
  for (size_t k = 0; k < args.size (); ++k)
    frame[k] = args[k]->eval (c);
  Value* saved = c.locals;
  c.locals     = frame;
  c.depth++;
  for (size_t k = 0; k < f->body.size () && !c.error; ++k)
    if (f->body[k]->exec (c, &r))
      break;
  c.depth--;
  c.locals = saved;
  return r;
}

/* ---- the parser ------------------------------------------------------ */
class Parser
{
public:
  Parser (const char* src, Vec<Func*>* funcs) : lx_ (src), funcs_ (funcs) {}
  bool program ()
  {
    /* first pass: the names of the functions, so calls may come first */
    {
      Lexer scan = lx_;
      while (scan.tok () != T_END)
        {
          if (scan.tok () == T_FN)
            {
              scan.next ();
              Func* f = new Func;
              f->name = scan.id ();
              funcs_->push (f);
            }
          scan.next ();
        }
    }
    while (lx_.tok () == T_FN && !err_)
      function ();
    return !err_ && lx_.tok () == T_END;
  }
  int line () const { return lx_.line (); }

private:
  void fail () { err_ = true; }
  void expect (const char* op)
  {
    if (!lx_.is (op))
      fail ();
    lx_.next ();
  }
  int find_func (const Str& n)
  {
    for (size_t k = 0; k < funcs_->size (); ++k)
      if ((*funcs_)[k]->name == n)
        return int (k);
    return -1;
  }
  int find_local (const Str& n)
  {
    for (size_t k = 0; k < names_.size (); ++k)
      if (names_[k] == n)
        return int (k);
    return -1;
  }
  unsigned add_local (const Str& n)
  {
    if (names_.size () >= kMaxLocals)
      fail ();
    names_.push (n);
    return unsigned (names_.size () - 1);
  }
  void function ()
  {
    lx_.next (); /* fn */
    const int fi = find_func (lx_.id ());
    if (fi < 0)
      return fail ();
    Func* f = (*funcs_)[size_t (fi)];
    names_.clear ();
    lx_.next ();
    expect ("(");
    while (lx_.tok () == T_ID)
      {
        add_local (lx_.id ());
        f->nparams++;
        lx_.next ();
        if (lx_.is (","))
          lx_.next ();
      }
    expect (")");
    expect ("{");
    while (!lx_.is ("}") && lx_.tok () != T_END && !err_)
      f->body.push (statement ());
    expect ("}");
    f->nlocals = unsigned (names_.size ());
  }
  Stmt* block_or_statement ()
  {
    if (!lx_.is ("{"))
      return statement ();
    lx_.next ();
    Block* b = new Block;
    while (!lx_.is ("}") && lx_.tok () != T_END && !err_)
      b->s.push (statement ());
    expect ("}");
    return b;
  }
  Stmt* statement ()
  {
    if (lx_.tok () == T_VAR)
      {
        lx_.next ();
        const unsigned s = add_local (lx_.id ());
        lx_.next ();
        expect ("=");
        Expr* e = expr ();
        expect (";");
        return new Assign (s, e);
      }
    if (lx_.tok () == T_IF)
      {
        lx_.next ();
        expect ("(");
        Expr* c = expr ();
        expect (")");
        Stmt* y = block_or_statement ();
        Stmt* n = nullptr;
        if (lx_.tok () == T_ELSE)
          {
            lx_.next ();
            n = block_or_statement ();
          }
        return new If (c, y, n);
      }
    if (lx_.tok () == T_WHILE)
      {
        lx_.next ();
        expect ("(");
        Expr* c = expr ();
        expect (")");
        return new While (c, block_or_statement ());
      }
    if (lx_.tok () == T_RETURN)
      {
        lx_.next ();
        Expr* e = expr ();
        expect (";");
        return new Return (e);
      }
    if (lx_.tok () == T_ID && find_func (lx_.id ()) < 0 && find_local (lx_.id ()) >= 0)
      {
        /* x = e;  or  a[i] = e; */
        const unsigned s = unsigned (find_local (lx_.id ()));
        lx_.next ();
        if (lx_.is ("["))
          {
            lx_.next ();
            Expr* i = expr ();
            expect ("]");
            expect ("=");
            Expr* e = expr ();
            expect (";");
            return new Store (new Local (s), i, e);
          }
        expect ("=");
        Expr* e = expr ();
        expect (";");
        return new Assign (s, e);
      }
    Expr* e = expr ();
    expect (";");
    return new ExprStmt (e);
  }

  /* precedence climbing: || && == != < <= > >= + - * / % */
  Expr* expr () { return binary (0); }
  static int prec (const Lexer& l)
  {
    static const struct
    {
      const char* op;
      int         p;
    } t[] = { { "||", 1 }, { "&&", 2 }, { "==", 3 }, { "!=", 3 }, { "<", 4 }, { "<=", 4 },
              { ">", 4 },  { ">=", 4 }, { "+", 5 },  { "-", 5 },  { "*", 6 }, { "/", 6 },
              { "%", 6 } };
    for (const auto& e : t)
      if (l.is (e.op))
        return e.p;
    return -1;
  }
  Expr* binary (int min)
  {
    Expr* l = unary ();
    for (;;)
      {
        const int p = prec (lx_);
        if (p < 0 || p < min)
          return l;
        static const char* const kOps[]
            = { "||", "&&", "==", "!=", "<=", ">=", "<", ">", "+", "-", "*", "/", "%" };
        char op[3] = { 0 };
        for (const char* s : kOps)
          if (lx_.is (s))
            {
              op[0] = s[0];
              op[1] = s[1];
              break;
            }
        lx_.next ();
        Expr* r = binary (p + 1);
        l       = make (op, l, r);
      }
  }
  static Expr* make (const char* op, Expr* l, Expr* r)
  {
    switch (op[0])
      {
      case '|': return new Binary<OpOr> (l, r);
      case '&': return new Binary<OpAnd> (l, r);
      case '=': return new Binary<OpEq> (l, r);
      case '!': return new Binary<OpNe> (l, r);
      case '<': return op[1] ? static_cast<Expr*> (new Binary<OpLe> (l, r)) : new Binary<OpLt> (l, r);
      case '>': return op[1] ? static_cast<Expr*> (new Binary<OpGe> (l, r)) : new Binary<OpGt> (l, r);
      case '+': return new Binary<OpAdd> (l, r);
      case '-': return new Binary<OpSub> (l, r);
      case '*': return new Binary<OpMul> (l, r);
      case '/': return new Binary<OpDiv> (l, r);
      default: return new Binary<OpMod> (l, r);
      }
  }
  Expr* unary ()
  {
    if (lx_.is ("-") || lx_.is ("!"))
      {
        const char op = lx_.is ("-") ? '-' : '!';
        lx_.next ();
        return new Unary (op, unary ());
      }
    return postfix ();
  }
  Expr* postfix ()
  {
    Expr* e = primary ();
    while (lx_.is ("["))
      {
        lx_.next ();
        Expr* i = expr ();
        expect ("]");
        e = new Index (e, i);
      }
    return e;
  }
  Expr* primary ()
  {
    if (lx_.tok () == T_NUM)
      {
        Expr* e = new Num (lx_.num ());
        lx_.next ();
        return e;
      }
    if (lx_.is ("("))
      {
        lx_.next ();
        Expr* e = expr ();
        expect (")");
        return e;
      }
    if (lx_.tok () != T_ID)
      {
        fail ();
        lx_.next ();
        return new Num (0);
      }
    const Str n = lx_.id ();
    lx_.next ();
    if (n == Str ("new", 3) || n == Str ("len", 3))
      {
        expect ("(");
        Expr* a = expr ();
        expect (")");
        return n == Str ("new", 3) ? static_cast<Expr*> (new NewArray (a)) : new Len (a);
      }
    const int f = find_func (n);
    if (f >= 0)
      {
        Call* c = new Call (unsigned (f));
        expect ("(");
        while (!lx_.is (")") && lx_.tok () != T_END && !err_)
          {
            c->args.push (expr ());
            if (lx_.is (","))
              lx_.next ();
          }
        expect (")");
        return c;
      }
    const int s = find_local (n);
    if (s < 0)
      {
        fail ();
        return new Num (0);
      }
    return new Local (unsigned (s));
  }

  Lexer       lx_;
  Vec<Func*>* funcs_;
  Vec<Str>    names_;
  bool        err_ = false;
};
} // namespace

/* Run SRC's main (). 0: its result in *out, the nodes evaluated in *steps;
 * -1: a syntax error; -2: a run-time error (bad index, division by zero,
 * too deep). */
int
script_run (const char* src, int32_t* out, uint32_t* steps)
{
  Vec<Func*> funcs;
  Heap       heap;
  Parser     ps (src, &funcs);
  int        rc = 0;
  if (!ps.program ())
    rc = -1;
  int mainf = -1;
  for (size_t k = 0; k < funcs.size (); ++k)
    if (funcs[k]->name == Str ("main", 4))
      mainf = int (k);
  if (rc == 0 && mainf < 0)
    rc = -1;
  if (rc == 0)
    {
      Ctx  c{ &heap, &funcs, nullptr, 0, false, 0 };
      Call call{ unsigned (mainf) };
      const Value v = call.eval (c);
      *out          = v.i;
      *steps        = c.steps;
      rc            = c.error ? -2 : 0;
    }
  for (size_t k = 0; k < funcs.size (); ++k)
    delete funcs[k];
  return rc;
}
