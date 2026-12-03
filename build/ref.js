const hitung = (a, b = 10) => (a ?? 0) * 2 + b;
const user = { id: 7, nama: "Archana" };
const hasil = hitung(user?.id, 5);
console.log("Booting MochiBerry...");
console.log(`User #${user.id} (${user.nama}) -> hasil: ${hasil}`);
