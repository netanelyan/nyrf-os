// Program: class-based bank simulation with accounts, transfers, interest, errors and a ledger
class InsufficientFunds extends Error {
  constructor(account, amount) {
    super(`Account ${account.id} cannot withdraw ${Bank.fmt(amount)} (balance ${Bank.fmt(account.balance)})`);
    this.name = "InsufficientFunds";
    this.accountId = account.id;
  }
}
class AccountFrozen extends Error {
  constructor(id) { super(`Account ${id} is frozen`); this.name = "AccountFrozen"; }
}

class Account {
  #cents = 0;
  #frozen = false;
  static #seq = 1000;
  constructor(owner, kind = "checking") {
    this.id = "AC" + ++Account.#seq;
    this.owner = owner;
    this.kind = kind;
    this.history = [];
  }
  get balance() { return this.#cents; }
  freeze() { this.#frozen = true; }
  unfreeze() { this.#frozen = false; }
  #check() { if (this.#frozen) throw new AccountFrozen(this.id); }
  deposit(cents, memo = "deposit") {
    this.#check();
    if (!Number.isInteger(cents) || cents <= 0) throw new RangeError("Invalid amount: " + cents);
    this.#cents += cents;
    this.history.push({ type: "credit", cents, memo, balance: this.#cents });
  }
  withdraw(cents, memo = "withdrawal") {
    this.#check();
    if (!Number.isInteger(cents) || cents <= 0) throw new RangeError("Invalid amount: " + cents);
    if (cents > this.#cents + this.overdraftLimit()) throw new InsufficientFunds(this, cents);
    this.#cents -= cents;
    this.history.push({ type: "debit", cents, memo, balance: this.#cents });
  }
  overdraftLimit() { return 0; }
  toString() { return `${this.kind}:${this.id}:${this.owner}:${Bank.fmt(this.#cents)}`; }
}
class SavingsAccount extends Account {
  constructor(owner, rateBp) { super(owner, "savings"); this.rateBp = rateBp; }
  applyInterest() {
    const interest = Math.round(this.balance * this.rateBp / 10000);
    if (interest > 0) this.deposit(interest, "interest");
    return interest;
  }
}
class CreditAccount extends Account {
  constructor(owner, limit) { super(owner, "credit"); this.limit = limit; }
  overdraftLimit() { return this.limit; }
}

class Bank {
  static fmt(cents) {
    const sign = cents < 0 ? "-" : "";
    const abs = Math.abs(cents);
    const whole = String(Math.floor(abs / 100)).replace(/\B(?=(\d{3})+(?!\d))/g, ",");
    return `${sign}$${whole}.${String(abs % 100).padStart(2, "0")}`;
  }
  constructor(name) { this.name = name; this.accounts = new Map(); this.ledger = []; }
  open(account) { this.accounts.set(account.id, account); return account; }
  get(id) { const a = this.accounts.get(id); if (!a) throw new ReferenceError("No account " + id); return a; }
  transfer(fromId, toId, cents) {
    const from = this.get(fromId), to = this.get(toId);
    let withdrawn = false;
    try {
      from.withdraw(cents, "transfer to " + toId);
      withdrawn = true;
      to.deposit(cents, "transfer from " + fromId);
      this.ledger.push({ ok: true, fromId, toId, cents });
      return true;
    } catch (e) {
      if (withdrawn) from.deposit(cents, "refund (" + e.name + ")");
      this.ledger.push({ ok: false, fromId, toId, cents, error: e.name });
      return false;
    }
  }
  totalDeposits() { let t = 0; for (const a of this.accounts.values()) t += a.balance; return t; }
  report() { return [...this.accounts.values()].sort((a, b) => b.balance - a.balance || (a.id < b.id ? -1 : 1)).map(String); }
}

const bank = new Bank("First JS Bank");
const alice = bank.open(new Account("Alice"));
const bob = bank.open(new SavingsAccount("Bob", 250));
const carol = bank.open(new CreditAccount("Carol", 50000));
alice.deposit(150000);
bob.deposit(1234567);
carol.deposit(100);
console.log("opened: " + [alice, bob, carol].map(a => a.id).join(","));
console.log("fmt samples: " + [0, 5, 99, 100, 123456789, -4250, 100000000].map(Bank.fmt).join(" | "));
console.log("transfer alice->bob 500.00: " + bank.transfer(alice.id, bob.id, 50000));
console.log("transfer alice->bob 2000.00: " + bank.transfer(alice.id, bob.id, 200000));
console.log("transfer carol->alice 400.00 (overdraft): " + bank.transfer(carol.id, alice.id, 40000));
console.log("transfer carol->alice 200.00 (over limit): " + bank.transfer(carol.id, alice.id, 20000));
console.log("interest for bob: " + Bank.fmt(bob.applyInterest()));
bob.freeze();
console.log("transfer to frozen: " + bank.transfer(alice.id, bob.id, 100));
try { bob.deposit(1); } catch (e) { console.log("frozen deposit: " + e.name + " - " + e.message); }
bob.unfreeze();
try { alice.withdraw(10 ** 9); } catch (e) { console.log("big withdrawal: " + e.name + " - " + e.message + " [" + e.accountId + "]"); }
try { alice.deposit(-5); } catch (e) { console.log("negative deposit: " + e.name + " " + (e instanceof RangeError)); }
try { alice.deposit(1.5); } catch (e) { console.log("fractional deposit: " + e.name); }
try { bank.get("AC9999"); } catch (e) { console.log("missing account: " + e.name + " - " + e.message); }
for (let month = 1; month <= 12; month++) bob.applyInterest();
console.log("bob after 12 months: " + Bank.fmt(bob.balance));
console.log("bob history entries: " + bob.history.length + ", last memo: " + bob.history.at(-1).memo);
console.log("ledger ok/failed: " + bank.ledger.filter(l => l.ok).length + "/" + bank.ledger.filter(l => !l.ok).length);
console.log("ledger errors: " + bank.ledger.filter(l => !l.ok).map(l => l.error).join(","));
console.log("total deposits: " + Bank.fmt(bank.totalDeposits()));
for (const line of bank.report()) console.log("report: " + line);
const statement = alice.history.map(h => `${h.type === "credit" ? "+" : "-"}${Bank.fmt(h.cents)} ${h.memo} => ${Bank.fmt(h.balance)}`);
for (const line of statement) console.log("alice: " + line);
console.log("instanceof: " + [bob instanceof SavingsAccount, bob instanceof Account, carol instanceof SavingsAccount].join(","));
console.log("private fields hidden: " + JSON.stringify(Object.keys(alice)));
const byKind = bank.report().reduce((acc, line) => { const kind = line.split(":")[0]; acc[kind] = (acc[kind] || 0) + 1; return acc; }, {});
console.log("accounts by kind: " + JSON.stringify(byKind));
