#pragma once
#include "Defs.h"


namespace Zazy {


  
class Token;
typedef std::shared_ptr<Token> token_t;

class Token {
public:
  Token(TokenT t, std::string le, std::string li, int32_t col, int32_t line):
    token(t), lexeme(le), literal(li), col(col), line(line) {}

  static void header() {
    printf("LINE  COL  TOKEN   LEXEME     LITERAL\n");
    printf("---- ----  ------  ---------- -------\n");
  }

  void print() {
    printf("%4d %4d  %-6s  %-10s %s\n", line, col, Name(token), lexeme.c_str(), literal.c_str());
  }

  const static char* Name(TokenT t) {
    switch (t) {
      case OP_PLUS: return "PLUS";        case OP_MINUS: return "MINUS";
      case OP_MORE: return "MORE";        case OP_MORE_OR_EQUAL: return "GTEQ";
      case OP_LESS: return "LESS";        case OP_LESS_OR_EQUAL: return "LTEQ";
      case OP_OR: return "LOGOR";         case OP_AND: return "LOGAND";
      case OP_NOT: return "XMARK";        case OP_INC: return "INC";
      case OP_DEC: return "DEC";          case OP_EQUAL: return "EQUAL";
      case OP_NOT_EQUAL: return "NOTEQ";  case OP_DOT: return "DOT";
      case OP_ARROW: return "ARROW";      case OP_DIV: return "DIV";
      case OP_MOD: return "MOD";          case BIT_OR: return "PIPE";
      case BIT_XOR: return "CARET";       case BIT_NOT: return "TILDE";
      case BIT_LEFT_SHIFT: return "LSHIFT"; case BIT_RIGHT_SHIFT: return "RSHIFT";
      case LEFT_BRACE: return "LPAREN";   case RIGHT_BRACE: return "RPAREN";
      case LEFT_SQUARE_BRACE: return "LBRACK"; case RIGHT_SQUARE_BRACE: return "RBRACK";
      case LEFT_CURLY_BRACE: return "LBRACE";  case RIGHT_CURLY_BRACE: return "RBRACE";
      case COMMA: return "COMMA";         case STAR: return "STAR";
      case AMPERSAND: return "AMPER";     case SEMICOLON: return "SEMI";
      case COLON: return "COLON";         case QUESTION_MARK: return "QMARK";
      case ASSIGN: return "ASSIGN";       case ASSIGN_PLUS: return "ASPLUS";
      case ASSIGN_MINUS: return "ASMINUS"; case ASSIGN_DIV: return "ASDIV";
      case ASSIGN_MOD: return "ASMOD";    case ASSIGN_MUL: return "ASMUL";
      case ASSIGN_BIT_OR: return "ASPIPE"; case ASSIGN_BIT_AND: return "ASAMPER";
      case ASSIGN_BIT_XOR: return "ASCARET"; case ASSIGN_SHL: return "ASLSHIFT";
      case ASSIGN_SHR: return "ASRSHIFT";
      case INVALID: return "INVALID";     case IDENTIFIER: return "IDENT";
      case STRING: return "STRING";       case NUMBER: return "NUMBER";   case FLOAT: return "FLOAT";
      case CHAR: return "CHAR";           case ASM_BLOCK: return "ASMBLK";
      case T_EOF: return "EOF";
      default: break;
    }
    for (auto& [name, tok] : Keywords()) if (tok == t) { static thread_local std::string s; s = Utils::Uppercase(const_cast<std::string&>(name)); return s.c_str(); }
    return "?";
  }

public:
  const TokenT token;
  const std::string lexeme;
  const std::string literal;   // NUMBER/CHAR: decimal value; STRING: decoded bytes; ASM_BLOCK: raw text

  const int32_t col;
  const int32_t line;          // 1-based line in the preprocessed source
};
};
