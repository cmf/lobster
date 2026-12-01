#ifndef LOBSTER_HOTRELOAD_INFO
#define LOBSTER_HOTRELOAD_INFO

#include "lobster/hotreload.h"

namespace lobster {

// These predicates are shared with codegen so a signature always has the same ordinal as
// its guard. The outer return on the last statement is not part of that statement.
inline Node *HotReloadStatement(Node *node, bool last) {
    return last ? AssertIs<Return>(node)->child : node;
}

inline bool HotReloadDeclaration(Node *node) {
    auto def = Is<Define>(node);
    return Is<EnumRef>(node) || Is<GUDTRef>(node) || Is<UDTRef>(node) || Is<FunRef>(node) ||
           (def && def->tsids.size() == 1 && def->tsids[0].sid->constprop);
}

struct HotReloadInfoBuilder {
    HotReloadInfo &info;

    // Length-prefix all parts, including arbitrary bytes in strings. Node kinds are exact
    // types: several distinct parser nodes have the same printable name.
    static void Part(string &out, string_view part) {
        append(out, part.size(), ":", part);
    }
    template<typename T> static void Number(string &out, T n) {
        append(out, +n, ";");
    }

    const string &File(const Line &line) const { return info.files[line.fileidx]; }

    string Identity(string_view name, const string &file) const {
        string key;
        Part(key, file);
        Part(key, name);
        return key;
    }
    string EnumIdentity(const Enum &e) const {
        // The parser requires at least one value in a valid enum.
        return Identity(e.name, e.vals.empty() ? string() : File(e.vals[0]->line));
    }
    string UDTIdentity(const UDT &udt) const {
        auto key = Identity(udt.g.name, File(udt.g.line));
        for (auto t : udt.bound_generics) Part(key, TypeKey(t));
        return key;
    }
    string TypeKey(UnTypeRef type, bool parsed = false) const {
        if (type.Null()) return "absent";
        string key;
        Number(key, type->t);
        if (type->Wrapped() || type->t == V_TYPEID) {
            Part(key, TypeKey(type->sub, parsed));
        } else if (type->IsEnum()) {
            Part(key, EnumIdentity(*type->e));
        } else if (IsUDT(type->t)) {
            Part(key, UDTIdentity(*type->udt));
            if (parsed) Part(key, type->udt->name);
        } else if (type->t == V_RESOURCE && type->rt) {
            Part(key, type->rt->name);
        } else if (parsed && type->t == V_FUNCTION && type->sf) {
            Part(key, Identity(type->sf->parent->name, File(type->sf->overload->declared_at)));
        } else if (parsed && type->t == V_TUPLE) {
            for (auto &elem : *type->tup) Part(key, TypeKey(elem.type, true));
        } else if (type->t == V_UUDT) {
            auto spec = type->spec_udt;
            Part(key, Identity(spec->gudt->name, File(spec->gudt->line)));
            for (auto t : spec->specializers) Part(key, TypeKey(t, parsed));
        } else if (type->t == V_TYPEVAR) {
            Part(key, type->tv->name);
        }
        return key;
    }

    bool Signature(Node &node, string &out) const {
        Part(out, typeid(node).name());
        Part(out, File(node.line));
        Number(out, node.Arity());
        auto given = [&](UnTypeRef type) { Part(out, TypeKey(type, true)); };
        auto types = [&](const vector<UnTypeRef> &list) {
            Number(out, list.size());
            for (auto t : list) given(t);
        };
        if (auto n = Is<Define>(node)) {
            Number(out, n->decl_constant);
            Number(out, n->decl_private);
            Number(out, n->decl_preferfree);
            // A pre-declaration has a DefaultVal child instead of an initializer.
            Number(out, n->tsids.size());
            for (auto &p : n->tsids) {
                Part(out, p.sid->id->name);
                Number(out, p.decl_withtype);
                given(p.giventype);
            }
        } else if (auto n = Is<GenericCall>(node)) {
            Part(out, n->name);
            Part(out, n->ns);
            Number(out, n->fromdot);
            Number(out, n->noparens);
            Number(out, n->super);
            types(n->specializers);
        } else if (auto n = Is<Call>(node)) {
            Part(out, n->sf->parent->name);
            Number(out, n->super);
            types(n->specializers);
        } else if (auto n = Is<NativeCall>(node)) {
            Part(out, n->nf->name);
        } else if (auto n = Is<IdentRef>(node)) {
            Part(out, n->sid->id->name);
        } else if (auto n = Is<FreeVarRef>(node)) {
            Part(out, n->fvd->name);
        } else if (auto n = Is<Dot>(node)) {
            Part(out, n->fld->name);
        } else if (auto n = Is<IntConstant>(node)) {
            Number(out, n->from != nullptr);
            if (n->from) {
                Part(out, EnumIdentity(*n->from->e));
                Part(out, n->from->name);
            } else {
                Number(out, n->integer);
            }
        } else if (auto n = Is<FloatConstant>(node)) {
            Part(out, { (const char *)&n->flt, sizeof(n->flt) });
        } else if (auto n = Is<StringConstant>(node)) {
            Part(out, n->str);
        } else if (auto n = Is<Nil>(node)) {
            given(n->giventype);
        } else if (auto n = Is<TypeAnnotation>(node)) {
            given(n->giventype);
        } else if (auto n = Is<IsType>(node)) {
            given(n->giventype);
            Number(out, n->accepts_nil);
        } else if (auto n = Is<VectorConstructor>(node)) {
            given(n->giventype);
        } else if (auto n = Is<ObjectConstructor>(node)) {
            given(n->giventype);
        } else if (auto n = Is<AutoConstructor>(node)) {
            given(n->giventype);
            Number(out, n->tags.size());
            for (auto tag : n->tags) Part(out, tag ? string_view(tag->name) : string_view());
        } else if (auto n = Is<Return>(node)) {
            Part(out, n->sf->parent->anonymous ? string_view() : n->sf->parent->name);
            Number(out, n->sf->lexical_parent == nullptr);  // `from program`.
            Number(out, n->make_void);
        } else if (auto n = Is<FunRef>(node)) {
            auto sf = n->sf;
            Number(out, sf->parent->anonymous);
            if (!sf->parent->anonymous) {
                Part(out, sf->parent->name);
            } else {
                types(sf->overload->givenargs);
                for (auto &arg : sf->args) {
                    Part(out, arg.sid->id->name);
                    Number(out, arg.sid->withtype);
                }
                given(sf->returngiventype);
                Number(out, sf->parent->default_args.size());
                for (auto arg : sf->parent->default_args) {
                    if (!Signature(*arg, out)) return false;
                }
                Number(out, sf->overload->freevardecls.size());
                for (auto decl : sf->overload->freevardecls) {
                    Part(out, decl->name);
                    given(decl->giventype);
                }
                if (!Signature(*sf->overload->gbody, out)) return false;
            }
        } else if (auto n = Is<Case>(node)) {
            Number(out, n->withtype);
            Number(out, n->out_of_range);
        } else if (auto n = Is<EnumCoercion>(node)) {
            Part(out, EnumIdentity(*n->e));
        } else if (auto n = Is<EnumRef>(node)) {
            Part(out, EnumIdentity(*n->e));
        } else if (auto n = Is<GUDTRef>(node)) {
            Part(out, Identity(n->gudt->name, File(n->gudt->line)));
            Number(out, n->predeclaration);
        } else if (auto n = Is<UDTRef>(node)) {
            Part(out, UDTIdentity(*n->udt));
            Part(out, n->udt->name);
        } else if (auto n = Is<Member>(node)) {
            Part(out, n->field()->id->name);
            Number(out, n->frame);
        } else if (!(Is<List>(node) || Is<Block>(node) || Is<Plus>(node) || Is<Minus>(node) ||
                     Is<Multiply>(node) || Is<Divide>(node) || Is<Mod>(node) || Is<And>(node) ||
                     Is<Or>(node) || Is<Not>(node) || Is<PreIncr>(node) || Is<PreDecr>(node) ||
                     Is<Equal>(node) || Is<NotEqual>(node) || Is<LessThan>(node) ||
                     Is<GreaterThan>(node) || Is<LessThanEq>(node) || Is<GreaterThanEq>(node) ||
                     Is<BitAnd>(node) || Is<BitOr>(node) || Is<Xor>(node) || Is<Negate>(node) ||
                     Is<ShiftLeft>(node) || Is<ShiftRight>(node) || Is<Assign>(node) ||
                     Is<PlusEq>(node) || Is<MinusEq>(node) || Is<MultiplyEq>(node) ||
                     Is<DivideEq>(node) || Is<ModEq>(node) || Is<AndEq>(node) || Is<OrEq>(node) ||
                     Is<XorEq>(node) || Is<ShiftLeftEq>(node) || Is<ShiftRightEq>(node) ||
                     Is<DefaultVal>(node) || Is<TypeOf>(node) || Is<Seq>(node) ||
                     Is<Indexing>(node) || Is<PostIncr>(node) || Is<PostDecr>(node) ||
                     Is<UnaryMinus>(node) || Is<IfThen>(node) || Is<IfElse>(node) ||
                     Is<While>(node) || Is<For>(node) || Is<ForLoopElem>(node) ||
                     Is<ForLoopCounter>(node) || Is<Switch>(node) || Is<Range>(node) ||
                     Is<Break>(node) || Is<Continue>(node) || Is<Assert>(node) ||
                     Is<MultipleReturn>(node) || Is<AssignList>(node))) {
            return false;
        }
        for (size_t i = 0; i < node.Arity(); i++) {
            if (!Signature(*node.Children()[i], out)) return false;
        }
        return true;
    }

    string RecordParsed(const SymbolTable &st, const Lex &lex,
                        const vector<optional<size_t>> &starts) {
        info = {};
        for (auto [i, file] : enumerate(lex.filenames)) {
            auto &[name, path] = file;
            std::error_code error;
            auto absolute = std::filesystem::absolute(path.empty() ? name : path, error);
            if (error) return cat("hot reload cannot identify source file ", name);
            info.files.push_back(absolute.string());
            if (!lex.source_files) info.sources.emplace(name, pair(path, lex.allsources[i]));
        }
        auto &body = *st.toplevel->overload->gbody;
        for (auto [i, c] : enumerate(body.children)) {
            auto stmt = HotReloadStatement(c, c == body.children.back());
            string signature;
            auto valid = Signature(*stmt, signature);
            auto start = i < starts.size() ? starts[i] : std::nullopt;
            info.statements.push_back({ valid ? optional<string>(std::move(signature)) : std::nullopt,
                                        File(stmt->line), stmt->line.line, start, {}, {} });
        }
        for (auto f : st.functiontable) {
            for (auto ov : f->overloads) {
                if (!ov->gbody) continue;
                ov->gbody->Any([&](Node *n) {
                    auto s = Is<Static>(n);
                    if (s) info.static_kind = s->frame ? "static_frame" : "static";
                    return s != nullptr;
                });
            }
        }
        return {};
    }

    template<typename CG>
    bool RecordGenerated(const SymbolTable &st, const CG &cg, const Block &body,
                         vector<vector<string>> &promotions) {
        if (info.statements.size() != body.children.size() ||
            promotions.size() != body.children.size()) return false;
        vector<HotReloadInfo::Statement> executable;
        for (auto [i, c] : enumerate(body.children)) {
            auto stmt = HotReloadStatement(c, c == body.children.back());
            if (HotReloadDeclaration(stmt)) continue;
            auto entry = std::move(info.statements[i]);
            entry.promotions = std::move(promotions[i]);
            if (auto def = Is<Define>(stmt)) {
                for (auto &p : def->tsids) {
                    auto sid = p.sid;
                    if (sid->constprop || sid->id->scopelevel != 1) continue;
                    entry.variables.push_back({ sid->id->name, TypeKey(sid->type),
                                                sid->Idx(), ValWidth(sid->type),
                                                Is<DefaultVal>(def->child) != nullptr });
                }
            }
            executable.push_back(std::move(entry));
        }
        info.statements = std::move(executable);

        set<string> identities;
        for (auto g : st.gudttable) {
            if (!identities.insert(Identity(g->name, File(g->line))).second)
                info.duplicate_types.push_back(g->name);
        }
        identities.clear();
        for (auto udt : st.udttable) {
            auto identity = UDTIdentity(*udt);
            if (!identities.insert(identity).second) info.duplicate_types.push_back(udt->g.name);
            auto root = udt->family_root;
            HotReloadInfo::ClassLayout layout { std::move(identity),
                root ? UDTIdentity(*root) : string(), udt->g.is_struct, udt->g.is_abstract, {},
                udt->numslots, root ? udt->FamilyIndex() : -1, {} };
            for (auto super = udt->ssuperclass; super; super = super->ssuperclass)
                layout.ancestors.push_back(UDTIdentity(*super));
            for (auto [i, f] : enumerate(udt->sfields)) {
                layout.fields.push_back({ udt->g.fields[i].id->name, TypeKey(f.type),
                    f.slot, f.bits, f.bitoff, !f.type.Null() && IsStruct(f.type->t) });
            }
            info.classes.push_back({ udt->name, std::move(layout), cg.udt_type_offsets[udt->idx],
                                     cg.udt_nil_type_offsets[udt->idx] });
        }
        identities.clear();
        for (auto e : st.enumtable) {
            auto identity = EnumIdentity(*e);
            if (!identities.insert(identity).second) info.duplicate_types.push_back(e->name);
            HotReloadInfo::Enumeration entry { e->name, std::move(identity), e->flags, {} };
            for (auto &v : e->vals) entry.members.push_back({ v->name, v->val });
            info.enums.push_back(std::move(entry));
        }
        info.code_positions.resize(cg.type_table.size(), false);
        constexpr auto function_slot = offsetof(TypeInfo, sfidx) / sizeof(type_elem_t);
        constexpr auto vtable_slot = offsetof(TypeInfo, vtable_start) / sizeof(type_elem_t);
        for (auto &[entry, offset] : cg.type_lookup) {
            if (entry[0] == (type_elem_t)RTT_FUNCTION)
                info.code_positions[offset + function_slot] = true;
        }
        for (auto &u : info.classes) {
            for (auto offset : { u.offset, u.nil_offset }) {
                if (offset >= 0) info.code_positions[offset + vtable_slot] = true;
            }
        }
        return true;
    }
};

}  // namespace lobster

#endif  // LOBSTER_HOTRELOAD_INFO
