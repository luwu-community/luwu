// This file is part of the Luwu programming language and is licensed under MIT License; see LICENSE.txt for details
#include "Core/Evaluator.h"

namespace Luwu::Dsl
{

// Contains the standard library prelude written in Luna, evaluated into every evaluator's global environment.
const char* lunaPrelude()
{
    return R"luna(
(define-syntax define-macro
  (lambda (stx)
    (syntax-case stx ()
      [(_ (name . params) body ...)
       (identifier? name)
       (if (macro-at-top-level?)
           #'(define-syntax name (%make-datum-transformer 'name (lambda params body ...)))
           (syntax-error stx "define-macro is only allowed at the top level (where the expander can see it before its uses)"))]
      [_ (syntax-error stx "define-macro is (define-macro (name params...) body...)")])))

(define (%map-acc f xs acc)
  (if (null? xs)
      (reverse acc)
      (%map-acc f (rest xs) (cons (f (first xs)) acc))))

(define (%map f xs)
  (%map-acc f xs '()))

~ Returns the second element of list xs.
(define (second xs) (first (rest xs)))

(define (%check-binding b)
  (if (if (pair? b) (equal? (first b) 'doc-comment) #f)
      (syntax-error b "A ~ comment on a let binding goes nowhere (it makes no C++); use ; for a Luna comment (forms that make code place theirs in it)")
      (if (if (pair? b) (if (list? b) (if (equal? (length b) 2) (symbol? (first b)) #f) #f) #f)
          #t
          (syntax-error b "A binding is [name value]"))))

(define (%check-bindings bindings who)
  (if (not (list? bindings))
      (syntax-error 0 (str who " takes bindings and a body: (" who " ([x value]...) body...)"))
      (if (null? bindings)
          #t
          (begin
            (%check-binding (first bindings))
            (%check-bindings (rest bindings) who)))))

(define-macro (and . xs)
  (if (null? xs)
      #t
      (if (null? (rest xs))
          (first xs)
          `(if ,(first xs) (and ,@(rest xs)) #f))))

(define-macro (letrec . args)
  (if (null? args)
      (syntax-error 0 "letrec takes bindings and a body: (letrec ([f value]...) body...)")
      ((lambda (bindings body)
         (begin
           (%check-bindings bindings "letrec")
           `((lambda ,(%map first bindings)
               ,@(%map (lambda (b) `(set! ,(first b) ,(second b))) bindings)
               ,@body)
             ,@(%map (lambda (_) (list (string->symbol "#:unassigned"))) bindings))))
       (first args) (rest args))))

(define-macro (let . args)
  (if (null? args)
      (syntax-error 0 "let takes bindings and a body: (let ([x value]...) body...)")
      (if (symbol? (first args))
          (if (null? (rest args))
              (syntax-error 0 "let takes bindings and a body: (let ([x value]...) body...)")
              ((lambda (name bindings body)
                 (begin
                   (%check-bindings bindings "let")
                   `((letrec ([,name (lambda ,(%map first bindings) ,@body)]) ,name) ,@(%map second bindings))))
               (first args) (second args) (rest (rest args))))
          ((lambda (bindings body)
             (begin
               (%check-bindings bindings "let")
               `((lambda ,(%map first bindings) ,@body) ,@(%map second bindings))))
           (first args) (rest args)))))

(define-macro (let* . args)
  (if (null? args)
      (syntax-error 0 "let* takes bindings and a body: (let* ([x value]...) body...)")
      ((lambda (bindings body)
         (begin
           (%check-bindings bindings "let*")
           (if (if (null? bindings) #t (null? (rest bindings)))
               `(let ,bindings ,@body)
               `(let (,(first bindings)) (let* ,(rest bindings) ,@body)))))
       (first args) (rest args))))

(define-macro (or . xs)
  (if (null? xs)
      #f
      (if (null? (rest xs))
          (first xs)
          ((lambda (t)
             `(let ([,t ,(first xs)]) (if ,t ,t (or ,@(rest xs)))))
           (gensym "or")))))

(define-macro (cond . clauses)
  (if (null? clauses)
      'nil
      ((lambda (clause rest-clauses)
         (if (if (pair? clause) (equal? (first clause) 'doc-comment) #f)
             (syntax-error clause "A ~ comment on a cond clause goes nowhere (it makes no C++); use ; for a Luna comment (forms that make code place theirs in it)")
             (if (if (pair? clause) (list? clause) #f)
                 (if (equal? (first clause) 'else)
                     (if (not (null? rest-clauses))
                         (syntax-error clause "else must be the last cond clause")
                         `(begin ,@(rest clause)))
                     (if (null? (rest clause))
                         `(or ,(first clause) (cond ,@rest-clauses))
                         `(if ,(first clause) (begin ,@(rest clause)) (cond ,@rest-clauses))))
                 (syntax-error clause "A cond clause is [test body...]"))))
       (first clauses) (rest clauses))))

~ Evaluates the body expressions when condition c holds, otherwise returns nil.
(define-macro (when c . body) `(if ,c (begin ,@body) nil))
~ Evaluates the body expressions unless condition c holds, otherwise returns nil.
(define-macro (unless c . body) `(if ,c nil (begin ,@body)))

(define (map f xs)
  (let loop ([xs xs] [acc nil])
    (if (null? xs) (reverse acc) (loop (rest xs) (cons (f (first xs)) acc)))))

(define (for-each f xs)
  (if (null? xs) nil (begin (f (first xs)) (for-each f (rest xs)))))

(define (filter keep? xs)
  (let loop ([xs xs] [acc nil])
    (cond [(null? xs) (reverse acc)]
          [(keep? (first xs)) (loop (rest xs) (cons (first xs) acc))]
          [else (loop (rest xs) acc)])))

(define (foldl f init xs)
  (if (null? xs) init (foldl f (f init (first xs)) (rest xs))))

(define (foldr f init xs)
  (foldl (lambda (acc x) (f x acc)) init (reverse xs)))

(define (any? pred xs)
  (cond [(null? xs) #f] [(pred (first xs)) #t] [else (any? pred (rest xs))]))

(define (all? pred xs)
  (cond [(null? xs) #t] [(pred (first xs)) (all? pred (rest xs))] [else #f]))

~ Defines a record type: (define-record name (field ...)).
~ Creates constructor (make-name field ...), predicate (name? x), and accessors (name-field r). Records are compared by identity.
(define-macro (define-record name fields)
  (let ([n (symbol->string name)])
    `(begin
       (define (,(string->symbol (str "make-" n)) ,@fields) (%make-record ',name ',fields ,@fields))
       (define (,(string->symbol (str n "?")) x) (record? x ',name))
       ,@(map (lambda (f) `(define (,(string->symbol (str n "-" (symbol->string f))) r) (record-ref r ',f))) fields))))

~ Sorts list xs in ascending order according to comparator less? using a stable merge sort.
(define (sort xs less?)
  (define (merge a b)
    (cond [(null? a) b]
          [(null? b) a]
          [(less? (first b) (first a)) (cons (first b) (merge a (rest b)))]
          [else (cons (first a) (merge (rest a) b))]))
  (let ([n (length xs)])
    (if (< n 2)
        xs
        (merge (sort (take xs (/ n 2)) less?) (sort (drop xs (/ n 2)) less?)))))

~ Returns list xs without its first n elements.
(define (drop xs n)
  (cond [(= n 0) xs] [(null? xs) xs] [else (drop (rest xs) (- n 1))]))

~ Combines elements of lists xs and ys into a list of pairs up to the length of the shorter list.
(define (zip xs ys)
  (cond [(null? xs) nil] [(null? ys) nil] [else (cons (list (first xs) (first ys)) (zip (rest xs) (rest ys)))]))

~ Returns the first n elements of list xs, or all elements if the list contains fewer.
(define (take xs n)
  (cond [(= n 0) nil] [(null? xs) nil] [else (cons (first xs) (take (rest xs) (- n 1)))]))

(define (range from to)
  (let loop ([i (- to 1)] [acc nil])
    (if (< i from) acc (loop (- i 1) (cons i acc)))))

~ Strips doc-comment forms from AST d, unwrapping documented forms and removing standalone comments.
(define (strip-comments d)
  (define (comment? x) (and (pair? x) (equal? (first x) 'doc-comment)))
  (define (standalone? x) (and (comment? x) (string? (last x))))
  (cond [(and (comment? d) (not (standalone? d))) (strip-comments (last d))]
        [(pair? d) (map strip-comments (filter (lambda (x) (not (standalone? x))) d))]
        [else d]))


~ Returns true if element x is a member of list xs according to equal?, otherwise false.
(define (member? x xs)
  (cond [(null? xs) #f] [(equal? x (first xs)) #t] [else (member? x (rest xs))]))

~ Dispatches on key matching clauses: (case key [(k ...) body ...] ... [else body ...]).
~ Matches keys using equal?. A clause may specify a single key or a parenthesized list of keys.
(define-macro (case key . clauses)
  (let ([k (gensym "key")])
    `(let ([,k ,key])
       (cond ,@(map (lambda (c)
                      (cond [(equal? (first c) 'else) c]
                            [(pair? (first c)) `[(member? ,k ',(first c)) ,@(rest c)]]
                            [else `[(equal? ,k ',(first c)) ,@(rest c)]]))
                    clauses)))))

(define (assoc key alist)
  (cond [(null? alist) #f] [(equal? (first (first alist)) key) (first alist)] [else (assoc key (rest alist))]))

;; ---- Control ---------------------------------------------------------------------

~ Calls (before), (thunk) and (after) in order and returns thunk's value. after also runs when control
~ leaves thunk early, through an error or a continuation captured outside it, and before runs again
~ when a continuation captured inside thunk is called from outside it.
(define (dynamic-wind before thunk after)
  (before)
  (%set-winders! (cons (cons before after) (%winders)))
  (let ([result (thunk)])
    (%set-winders! (rest (%winders)))
    (after)
    result))

;; Moves the dynamic-wind state to target: runs the after thunks of the entries being left (innermost first), then
;; the before thunks of the entries being entered (outermost first). Each thunk runs with the winders outside its
;; own entry. The lists share their common tail.
(define (%wind-to target)
  (let* ([current (%winders)] [lc (length current)] [lt (length target)]
         [common (let loop ([a (drop current (max 0 (- lc lt)))] [b (drop target (max 0 (- lt lc)))])
                   (if (eq? a b) a (loop (rest a) (rest b))))])
    (let leave ()
      (unless (eq? (%winders) common)
        (let ([entry (first (%winders))])
          (%set-winders! (rest (%winders)))
          ((rest entry))
          (leave))))
    (for-each (lambda (entered)
                ((first (first entered)))
                (%set-winders! entered))
              (let collect ([w target] [acc nil]) (if (eq? w common) acc (collect (rest w) (cons w acc)))))))

;; Called by the machine to resume a continuation captured under different dynamic-wind entries
(define (%unwind-to k value)
  (%wind-to (%continuation-winders k))
  (%continue k value))

~ Evaluates body with temporary dynamic parameter bindings; bindings are restored on return or error,
~ and swapped back in when a continuation re-enters body.
(define-macro (parameterize bindings . body)
  (unless (and (list? bindings) (all? (lambda (b) (and (list? b) (= (length b) 2))) bindings))
    (error "parameterize bindings are [parameter-expression value-expression]"))
  `(%parameterize (list ,@(map (lambda (b) `(list ,(first b) ,(second b))) bindings))
                  (lambda () ,@body)))

(define (%parameterize bindings thunk)
  (let loop ([bs bindings] [seen nil])
    (unless (null? bs)
      (unless (parameter? (first (first bs))) (error "parameterize bindings require a parameter and a value"))
      (when (member? (first (first bs)) seen) (error "parameterize binds one parameter twice"))
      (loop (rest bs) (cons (first (first bs)) seen))))
  ;; Each cell holds a parameter and the value to swap in: the new one inside body, the saved one outside it
  (let* ([cells (map (lambda (b) (vector (first b) (second b))) bindings)]
         [swap (lambda ()
                 (for-each (lambda (cell)
                             (let ([old ((vector-ref cell 0))])
                               ((vector-ref cell 0) (vector-ref cell 1))
                               (vector-set! cell 1 old)))
                           cells))])
    (dynamic-wind swap thunk swap)))

;; ---- Errors ----------------------------------------------------------------------

~ What error and syntax-error raise, as builtins' errors are raised too: a message, the irritants after it,
~ and where it happened. (error-object-text e) and (error-object-location e) give them as strings.
(define-record error-object (message irritants where))

~ The message and irritants of error object e as display writes them, separated by spaces: what an
~ uncaught error says.
(define (error-object-text e) (%error-text (error-object-message e) (error-object-irritants e)))

~ Where error object e happened, as file:line:col ("" when that's unknown).
(define (error-object-location e) (%location->string (error-object-where e)))

;; The handlers for what's raised in the current dynamic extent, innermost first
(define %exception-handlers (make-parameter nil))

~ Calls thunk with handler for what's raised in its dynamic extent. The handler is called with what was raised,
~ in the dynamic environment of the raise except that the handlers outside this one are installed.
(define (with-exception-handler handler thunk)
  (parameterize ([%exception-handlers (cons handler (%exception-handlers))]) (thunk)))

(define (%raise obj site continuable?)
  (let ([handlers (%exception-handlers)])
    (if (null? handlers)
        (if (error-object? obj)
            (%uncaught-error (error-object-text obj) (error-object-where obj))
            (%uncaught-error (str "Nothing handled the raise of " (%error-text obj nil)) site))
        (parameterize ([%exception-handlers (rest handlers)])
          (let ([value ((first handlers) obj)])
            (if continuable?
                value
                (raise (make-error-object "A handler returned from the raise of" (list (if (error-object? obj) (error-object-text obj) obj))
                                          site))))))))

~ Raises obj to the innermost handler, which can't return. With no handler it's a compile error, which for an
~ error object is its text at its location.
(define (raise obj) (%raise obj (%call-site) #f))

~ Raises obj to the innermost handler and returns what it returns.
(define (raise-continuable obj) (%raise obj (%call-site) #t))

~ Raises an error object for message and the irritants after it, located where error is called.
(define (error message . irritants) (raise (make-error-object message irritants (%call-site))))

~ In a macro: raises an error object located at the source of datum, or at the element of the macro call
~ when datum is its position, or else at the macro call.
(define (syntax-error datum message . more) (raise (make-error-object message more (%syntax-location datum (%call-site)))))

;; Raises an error from a builtin or the machine, for which the machine calls this while a handler is installed
(define (%raise-native-error message where) (raise (make-error-object message nil where)))

~ Calls thunk, appending " (context)" to the text of an error raised in it.
(define (with-error-context context thunk)
  (unless (string? context) (error "with-error-context takes a string and a procedure"))
  (with-exception-handler
    (lambda (e)
      (raise (if (error-object? e) (make-error-object (str (error-object-text e) " (" context ")") nil (error-object-where e)) e)))
    thunk))

~ (guard (var clause...) body...) evaluates body; when something is raised in it, leaves body's dynamic
~ extent, binds var to it and evaluates the first cond clause that holds. With none holding, it's raised
~ again from there.
~ E.g. (guard (e [(error-object? e) (error-object-text e)]) (risky)).
(define-macro (guard spec . body)
  (unless (and (list? spec) (pair? spec) (symbol? (first spec))) (syntax-error 1 "guard is (guard (var clause...) body...)"))
  (when (null? body) (syntax-error 0 "guard has a body: (guard (var clause...) body...)"))
  (let* ([k (gensym "guard")] [raised (gensym "raised")] [value (gensym "value")] [clauses (rest spec)]
         [has-else (and (pair? clauses) (pair? (last clauses)) (equal? (first (last clauses)) 'else))])
    `((call/cc
        (lambda (,k)
          (with-exception-handler
            (lambda (,raised)
              (,k (lambda ()
                    (let ([,(first spec) ,raised])
                      (cond ,@clauses ,@(if has-else nil `([else (raise ,raised)])))))))
            (lambda () (let ([,value (begin ,@body)]) (lambda () ,value)))))))))

;; Pattern compilation uses continuations at expansion time. Each projection is
;; evaluated once; clause failure is a thunk, avoiding exponential expansions.
(define (%match-bindings bindings body)
  `(let ,(map (lambda (b) (list (first b) (second b))) (reverse bindings)) ,@body))

(define (%match-components patterns expressions bindings yes no)
  (if (null? patterns) (yes bindings)
      (%match-pattern (first patterns) (first expressions) bindings
        (lambda (more) (%match-components (rest patterns) (rest expressions) more yes no)) no)))

(define (%match-list patterns value bindings yes no)
  (cond [(null? patterns) `(if (null? ,value) ,(yes bindings) ,no)]
        [(not (pair? patterns)) (%match-pattern patterns value bindings yes no)]
        [else `(if (pair? ,value)
                   ,(%match-pattern (first patterns) `(first ,value) bindings
                      (lambda (more) (%match-pattern-list-tail (rest patterns) `(rest ,value) more yes no)) no)
                   ,no)]))
(define (%match-pattern-list-tail patterns expression bindings yes no)
  (let ([tail (gensym "tail")])
    `(let ([,tail ,expression]) ,(%match-list patterns tail bindings yes no))))

(define (%match-fields fields value bindings yes no)
  (if (null? fields) (yes bindings)
      (let ([field (first fields)])
        (unless (and (list? field) (= (length field) 2) (symbol? (first field)))
          (error "A record pattern field is [field pattern]"))
        `(if (record-has? ,value ',(first field))
             ,(%match-pattern (second field) `(record-ref ,value ',(first field)) bindings
                (lambda (more) (%match-fields (rest fields) value more yes no)) no)
             ,no))))

(define (%match-pattern pattern expression bindings yes no)
  (let ([value (gensym "matched")])
    `(let ([,value ,expression])
       ,(cond
          [(equal? pattern '_) (yes bindings)]
          [(equal? pattern 'nil) `(if (null? ,value) ,(yes bindings) ,no)]
          [(and (symbol? pattern) (not (equal? pattern 'nil)))
           (let ([known (assoc pattern bindings)])
             (if known `(if (equal? ,value ,(second known)) ,(yes bindings) ,no)
                 (yes (cons (list pattern value) bindings))))]
          [(not (pair? pattern)) `(if (equal? ,value ',pattern) ,(yes bindings) ,no)]
          [(equal? (first pattern) 'quote)
           (unless (= (length pattern) 2) (error "A quoted match pattern contains one datum"))
           `(if (equal? ,value ',(second pattern)) ,(yes bindings) ,no)]
          [(equal? (first pattern) 'cons)
           (unless (= (length pattern) 3) (error "A cons match pattern has two parts"))
           `(if (pair? ,value)
                ,(%match-components (rest pattern) (list `(first ,value) `(rest ,value)) bindings yes no) ,no)]
          [(equal? (first pattern) 'vector)
           `(if (and (vector? ,value) (= (vector-length ,value) ,(- (length pattern) 1)))
                ,(%match-components (rest pattern)
                    (map (lambda (i) `(vector-ref ,value ,i)) (range 0 (- (length pattern) 1))) bindings yes no) ,no)]
          [(equal? (first pattern) 'record)
           (unless (and (> (length pattern) 1) (symbol? (second pattern)))
             (error "A record pattern is (record type [field pattern]...)"))
           `(if (record? ,value ',(second pattern))
                ,(%match-fields (drop pattern 2) value bindings yes no) ,no)]
          [(equal? (first pattern) '?)
           (unless (or (= (length pattern) 2) (= (length pattern) 3)) (error "A predicate pattern is (? predicate [pattern])"))
           `(if (,(second pattern) ,value)
                ,(if (= (length pattern) 3) (%match-pattern (nth pattern 2) value bindings yes no) (yes bindings)) ,no)]
          [(equal? (first pattern) 'and)
           (%match-components (rest pattern) (map (lambda (_) value) (rest pattern)) bindings yes no)]
          [else (%match-list (if (equal? (first pattern) 'list) (rest pattern) pattern) value bindings yes no)]))))

(define (%match-clauses value clauses)
  (if (null? clauses) `(error "match: no matching clause" ,value)
      (let* ([clause (first clauses)] [next (gensym "next-clause")])
        (unless (and (list? clause) (>= (length clause) 2)) (error "A match clause is [pattern body...]"))
        (if (equal? (first clause) 'else)
            (begin
              (unless (null? (rest clauses)) (error "match: else must be the last clause"))
              `(begin ,@(rest clause)))
            (let* ([forms (rest clause)]
                   [guard (and (pair? (first forms)) (equal? (first (first forms)) 'when))]
                   [body (if guard (rest forms) forms)])
              (when (and guard (not (= (length (first forms)) 2))) (error "A match guard is (when expression)"))
              `(let ([,next (lambda () ,(%match-clauses value (rest clauses)))])
                 ,(%match-pattern (first clause) value nil
                    (lambda (bindings)
                      (%match-bindings bindings
                        (if guard (list `(if ,(second (first forms)) (begin ,@body) (,next))) body)))
                    `(,next))))))))

~ Matches value once against clauses. Supports literals, bindings, _, lists, cons, vector, record, ? and and patterns, plus (when guard).
(define-macro (match expression . clauses)
  (let ([value (gensym "match")]) `(let ([,value ,expression]) ,(%match-clauses value clauses))))

~ Destructures parallel initializers and evaluates body with the matched bindings.
(define-macro (match-let bindings . body)
  (unless (and (list? bindings) (all? (lambda (b) (and (list? b) (= (length b) 2))) bindings))
    (error "match-let bindings are [pattern expression]"))
  `(match (list ,@(map second bindings)) [(list ,@(map first bindings)) ,@body]))

~ Returns the first matching element, or default (#f when omitted).
(define (find predicate xs . default)
  (when (> (length default) 1) (error "find accepts one optional default"))
  (cond [(null? xs) (if (null? default) #f (first default))]
        [(predicate (first xs)) (first xs)]
        [else (apply find predicate (rest xs) default)]))

~ Maps each element, retaining every result except #f; nil is retained.
(define (filter-map procedure xs)
  (let loop ([xs xs] [out nil])
    (if (null? xs) (reverse out)
        (let ([v (procedure (first xs))]) (loop (rest xs) (if (equal? v #f) out (cons v out)))))))

~ Maps elements to proper lists and concatenates the results.
(define (append-map procedure xs)
  (apply append (map procedure xs)))

~ Returns (matching nonmatching), preserving order in both lists.
(define (partition predicate xs)
  (let loop ([xs xs] [yes nil] [no nil])
    (cond [(null? xs) (list (reverse yes) (reverse no))]
          [(predicate (first xs)) (loop (rest xs) (cons (first xs) yes) no)]
          [else (loop (rest xs) yes (cons (first xs) no))])))

~ Keeps the first element for each structural key, in input order.
(define (unique-by key xs)
  (let ([seen (make-set)]) (filter (lambda (x) (set-add! seen (key x))) xs)))

~ Groups elements into an insertion-ordered table of key to list, preserving group order.
(define (group-by key xs)
  (let ([groups (make-table)])
    (for-each (lambda (x) (table-update! groups (key x) (lambda (old) (cons x old)) nil)) xs)
    (for-each (lambda (k) (table-update! groups k reverse)) (table-keys groups))
    groups))

~ Updates several existing record fields in one immutable copy. Field expressions evaluate left to right.
(define-macro (record-update record . fields)
  (unless (all? (lambda (f) (and (list? f) (= (length f) 2) (symbol? (first f)))) fields)
    (error "record-update fields are [field expression]"))
  `(%record-update ,record (list ,@(map (lambda (f) `(list ',(first f) ,(second f))) fields))))

;; ---- Datatypes -------------------------------------------------------------------

;; Checks up front that andmap's or ormap's lists have the same length, even when f stops it early.
(define (%same-lengths who lists)
  (let ([n (length (first lists))])
    (unless (all? (lambda (l) (= (length l) n)) lists) (error (str who " takes lists of the same length")))
    lists))

~ Applies f to the elements of one or more lists in order (elementwise across several), stopping
~ at the first #f result. Returns #f then, else the last result (#t for empty lists).
~ E.g. (andmap int? xs) or (andmap < xs ys).
(define (andmap f xs . more)
  (let loop ([lists (%same-lengths "andmap" (cons xs more))] [result #t])
    (if (null? (first lists))
        result
        (let ([r (apply f (map first lists))])
          (if r (loop (map rest lists) r) #f)))))

~ Applies f to the elements of one or more lists in order (elementwise across several) and returns
~ the first result that isn't #f, or #f when there's none. E.g. (ormap string? xs).
(define (ormap f xs . more)
  (let loop ([lists (%same-lengths "ormap" (cons xs more))])
    (if (null? (first lists))
        #f
        (let ([r (apply f (map first lists))])
          (if r r (loop (map rest lists)))))))

~ A predicate that accepts any value, for datatype fields that take anything.
(define (anything? x) #t)

~ Tests whether x is #f.
(define (false? x) (equal? x #f))

~ Makes a predicate accepting a value when any of predicates does, e.g. (either int? false?).
(define (either . predicates)
  (lambda (x) (ormap (lambda (p) (p x)) predicates)))

~ Makes a predicate accepting a list whose elements all satisfy predicate.
(define (list-of predicate)
  (lambda (x) (and (list? x) (andmap predicate x))))

;; The datatypes defined so far, as (name (variant field...)...): what cases checks its clauses against
(define %datatypes nil)

(define (%datatype-variant-name type variant) (string->symbol (str type ":" variant)))

;; The global holding the set of a datatype's variant record types, for O(1) membership tests
(define (%datatype-tags-name type) (string->symbol (str "%datatype-tags:" type)))

~ Defines a sum type: (define-datatype name [variant (field predicate)...]...).
~ Each variant is a record type with its own fields. Creates a constructor (name:variant field...)
~ that checks every field with its predicate, a predicate for each variant (name:variant? x) and
~ for the type (name? x). (cases name ...) dispatches on the variants and checks that it covers
~ all of them.
(define-macro (define-datatype name . variants)
  (unless (symbol? name) (syntax-error 1 "define-datatype takes a name: (define-datatype name [variant (field predicate)...]...)"))
  (when (null? variants) (syntax-error 0 (str "define-datatype " name " needs at least one variant")))
  (when (assoc name %datatypes) (syntax-error 1 (str "Duplicate define-datatype " name)))
  (let ([parsed
         (foldl (lambda (seen v)
                  (unless (and (list? v) (pair? v) (symbol? (first v)))
                    (syntax-error v "A datatype variant is [variant (field predicate)...]"))
                  (when (assoc (first v) seen) (syntax-error v (str "Duplicate variant " (first v) " in define-datatype " name)))
                  (let ([fields (foldl (lambda (fields f)
                                         (unless (and (list? f) (= (length f) 2) (symbol? (first f)))
                                           (syntax-error f "A datatype field is (field predicate)"))
                                         (when (assoc (first f) fields)
                                           (syntax-error f (str "Duplicate field " (first f) " in variant " (first v))))
                                         (append fields (list f)))
                                       nil (rest v))])
                    (append seen (list (cons (first v) fields)))))
                nil variants)])
    `(begin
       (set! %datatypes (cons '(,name ,@(map (lambda (v) (cons (first v) (map first (rest v)))) parsed)) %datatypes))
       ,@(apply append
           (map (lambda (v)
                  (let* ([tag (%datatype-variant-name name (first v))] [fields (map first (rest v))])
                    (list `(define (,tag ,@fields)
                             ;; checked here rather than in a helper, so a failure points at this define-datatype
                             ,@(map (lambda (f)
                                      `(unless (,(second f) ,(first f))
                                         (error ,(str tag ": " (first f) " has to satisfy " (second f) ", got") ,(first f))))
                                    (rest v))
                             (%make-record ',tag ',fields ,@fields))
                          `(define (,(string->symbol (str tag "?")) x) (record? x ',tag)))))
                parsed))
       (define ,(%datatype-tags-name name) (list->set ',(map (lambda (v) (%datatype-variant-name name (first v))) parsed)))
       (define (,(string->symbol (str name "?")) x)
         (and (record? x) (set-has? ,(%datatype-tags-name name) (record-type x)))))))

~ Dispatches on the variant of a datatype value:
~ (cases name expression [(variant field...) body...]... [else body...]).
~ Binds each named field (_ skips one). Every variant needs a clause unless there is an else,
~ and an else has to be reachable. A value that isn't the datatype is an error, else or not.
(define-macro (cases type expression . clauses)
  (let ([known (assoc type %datatypes)])
    (unless known (syntax-error 1 (str "cases: " type " isn't a define-datatype")))
    (let* ([variants (rest known)]
           [else-clause (and (pair? clauses) (pair? (last clauses)) (equal? (first (last clauses)) 'else) (last clauses))]
           [variant-clauses (if else-clause (take clauses (- (length clauses) 1)) clauses)]
           [value (gensym "cases")])
      (foldl (lambda (seen c)
               (unless (and (list? c) (>= (length c) 2) (pair? (first c)) (symbol? (first (first c))))
                 (syntax-error c (if (and (pair? c) (equal? (first c) 'else))
                                     "cases: [else ...] has to be the last clause"
                                     "A cases clause is [(variant field...) body...] or [else body...]")))
               (let* ([pattern (first c)] [variant (assoc (first pattern) variants)])
                 (unless variant (syntax-error c (str "cases: " (first pattern) " isn't a variant of " type)))
                 (when (member? (first pattern) seen) (syntax-error c (str "cases: duplicate clause for " (first pattern))))
                 (unless (= (length (rest pattern)) (length (rest variant)))
                   (syntax-error c (str "cases: " type ":" (first pattern) " has " (length (rest variant)) " field(s) ("
                                        (string-join (map symbol->string (rest variant)) " ") ")")))
                 (cons (first pattern) seen)))
             nil variant-clauses)
      (let ([missing (filter (lambda (v) (not (any? (lambda (c) (equal? (first (first c)) (first v))) variant-clauses))) variants)])
        (when (and (not else-clause) (pair? missing))
          (syntax-error 0 (str "cases over " type " misses " (string-join (map (lambda (v) (symbol->string (first v))) missing) ", ")
                               " (handle them or add [else ...])")))
        (when (and else-clause (null? missing))
          (syntax-error else-clause (str "cases: every variant of " type " has a clause, so [else ...] is unreachable"))))
      `(let ([,value ,expression])
         (cond
           ,@(map (lambda (c)
                    (let* ([pattern (first c)] [variant (assoc (first pattern) variants)])
                      `[(record? ,value ',(%datatype-variant-name type (first pattern)))
                        (let ,(filter (lambda (b) b)
                                      (map (lambda (pair)
                                             (and (not (equal? (first pair) '_)) `[,(first pair) (record-ref ,value ',(second pair))]))
                                           (zip (rest pattern) (rest variant))))
                          ,@(rest c))]))
                  variant-clauses)
           ;; else is for this type's other variants: anything else is an error, with or without one
           [else ,(if else-clause
                      `(if (and (record? ,value) (set-has? ,(%datatype-tags-name type) (record-type ,value)))
                           (begin ,@(rest else-clause))
                           (error ,(str "cases: not a " type ":") ,value))
                      `(error ,(str "cases: not a " type ":") ,value))])))))

~ Solves dataflow with a deterministic worklist. transfer(node,facts) computes a new fact; dependents(node) gives affected nodes. initial(node) seeds facts.
(define (worklist-fixpoint nodes dependents transfer initial . limit)
  (let ([facts (make-table :identity)] [queued (make-set :identity)]
        [budget (if (null? limit) 100000 (first limit))]
        [same? (if (= (length limit) 2) (second limit) equal?)])
    (when (> (length limit) 2) (error "worklist-fixpoint accepts an optional budget and fact comparator"))
    (unless (and (int? budget) (> budget 0)) (error "worklist-fixpoint requires a positive step budget"))
    (for-each (lambda (n) (table-set! facts n (initial n))) nodes)
    (let solve ([front (filter (lambda (n) (set-add! queued n)) nodes)] [back nil] [steps 0])
      (cond [(null? front) (if (null? back) facts (solve (reverse back) nil steps))]
            [(>= steps budget) (error "worklist-fixpoint exceeded its step budget" budget)]
            [else
             (let* ([node (first front)]
                    [_ (set-delete! queued node)]
                    [value (transfer node facts)])
               (if (same? value (table-ref facts node)) (solve (rest front) back (+ steps 1))
                   (begin
                     (table-set! facts node value)
                     (let ([added (filter (lambda (n)
                                           (unless (table-has? facts n) (error "Unknown worklist dependent" n))
                                           (set-add! queued n)) (dependents node))])
                       (solve (rest front) (append (reverse added) back) (+ steps 1))))))]))))

)luna";
}

} // namespace Luwu::Dsl
